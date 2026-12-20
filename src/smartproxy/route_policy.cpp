#include "smartproxy/route_policy.hpp"
#include "smartproxy/route_statistics.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace mb2::smartproxy {
namespace {

using Address = std::tuple<ProxyProtocol, std::string, std::uint16_t>;
using AddressView = std::tuple<ProxyProtocol, std::string_view, std::uint16_t>;

AddressView addressOf(const ProxyEndpoint& endpoint) noexcept
{
    return {endpoint.protocol(), endpoint.host(), endpoint.port()};
}

bool needsProxyCooldown(RouteOutcome outcome) noexcept
{
    return outcome == RouteOutcome::proxyConnectionFailed ||
           outcome == RouteOutcome::proxyUnavailable ||
           outcome == RouteOutcome::proxyAuthenticationRejected;
}

} // namespace

struct RoutePolicy::Entry {
    struct Capacity {
        std::size_t active = 0;
    };

    Entry(ProxyEndpoint routeEndpoint, std::shared_ptr<Capacity> endpointCapacity)
        : endpoint(std::move(routeEndpoint)), capacity(std::move(endpointCapacity))
    {
    }

    const ProxyEndpoint endpoint;
    const std::shared_ptr<Capacity> capacity;
    std::shared_ptr<RouteStatistics> session;
    TimePoint availableAt = TimePoint::min();
    bool delivered = false;
};

// Shared by the currently outstanding parts of one worker. Replacing the list
// detaches old groups, so a late callback cannot change the new assignment.
struct RoutePolicy::Assignment {
    std::size_t index{};
    std::size_t outstanding{};
    bool completed = false;
};

struct RoutePolicy::State {
    explicit State(Limits policyLimits) : limits(policyLimits) {}

    const Limits limits;
    std::mutex mutex;
    std::vector<std::shared_ptr<Entry>> configured;
    // Pools of active leases survive a config update, even after an address is removed.
    std::map<Address, std::weak_ptr<Entry::Capacity>> capacities;
    std::size_t active = 0;
    std::size_t next = 0;
    std::map<unsigned, std::shared_ptr<Assignment>> assignments;
};

RoutePolicy::RoutePolicy(Limits limits)
{
    if (limits.authorizedEndpoints == 0 || limits.concurrentRequests == 0 ||
        limits.concurrentRequestsPerEndpoint == 0 ||
        limits.concurrentRequestsPerEndpoint > limits.concurrentRequests ||
        limits.proxyCooldown <= Clock::duration::zero()) {
        throw std::invalid_argument("Invalid SmartProxy route limits");
    }
    mState = std::make_shared<State>(limits);
}

bool RoutePolicy::replaceRoutes(const std::vector<ProxyEndpoint>& endpoints,
                                const std::vector<std::shared_ptr<RouteStatistics>>& session)
{
    if ((!session.empty() && session.size() != endpoints.size()) || endpoints.size() > mState->limits.authorizedEndpoints) {
        return false;
    }

    {
        std::set<AddressView> distinct;
        for (const auto& endpoint : endpoints) {
            if (endpoint.port() == 0 || !distinct.insert(addressOf(endpoint)).second) {
                return false;
            }
        }
    }

    std::vector<std::shared_ptr<Entry>> replacement;
    replacement.reserve(endpoints.size());
    std::lock_guard lock(mState->mutex);
    const auto endpointOf = [](const auto& entry) -> const ProxyEndpoint& { return entry->endpoint; };
    if (session.empty() && std::ranges::equal(endpoints, mState->configured, {}, std::identity{}, endpointOf)) {
        return true;
    }

    std::map<AddressView, std::shared_ptr<Entry>> current;
    for (const auto& entry : mState->configured) {
        current.emplace(addressOf(entry->endpoint), entry);
    }
    for (const auto& endpoint : endpoints) {
        const auto health = session.empty() ? nullptr : session[replacement.size()];
        const auto address = addressOf(endpoint);
        const auto existing = current.find(address);
        if (existing != current.end() && existing->second->endpoint == endpoint && existing->second->session == health) {
            replacement.push_back(existing->second);
            continue;
        }

        auto& reference = mState->capacities[Address(address)];
        auto capacity = reference.lock();
        if (!capacity) {
            capacity = std::make_shared<Entry::Capacity>();
            reference = capacity;
        }
        replacement.push_back(std::make_shared<Entry>(endpoint, std::move(capacity)));
        replacement.back()->session = health;
    }

    mState->configured.swap(replacement);
    mState->assignments.clear();
    mState->next = mState->configured.empty() ? 0 : mState->next % mState->configured.size();
    current.clear();
    replacement.clear();
    std::erase_if(mState->capacities, [](const auto& item) { return item.second.expired(); });
    return true;
}

std::optional<RoutePolicy::Lease> RoutePolicy::acquire(RouteMode mode, TimePoint now, std::optional<unsigned> worker)
{
    std::lock_guard lock(mState->mutex);
    if (mState->active == mState->limits.concurrentRequests) {
        return std::nullopt;
    }
    if (mode == RouteMode::direct) {
        ++mState->active;
        return Lease(mState, {});
    }

    const auto size = mState->configured.size();
    if (size == 0) return std::nullopt;
    const auto reusable = [&](const Assignment& slot) {
        return mState->limits.rotateAfterSuccess && !slot.outstanding && slot.completed;
    };
    auto start = mState->next;
    std::shared_ptr<Assignment> slot;
    if (worker) {
        const auto found = mState->assignments.find(*worker);
        if (found != mState->assignments.end()) slot = found->second;
        start = slot ? (slot->index + (reusable(*slot) ? 1 : 0)) % size : *worker % size;
    }
    // A worker with outstanding parts cannot change routes. Otherwise prefer the next
    // available route after success and allow reuse of the previous one as a last resort.
    const auto reserve = [&](std::size_t index) {
        const auto& candidate = mState->configured[index];
        if (worker) {
            if (!slot) {
                slot = std::make_shared<Assignment>();
                mState->assignments.emplace(*worker, slot);
            }
            if (!slot->outstanding) slot->completed = true;
            slot->index = index;
            ++slot->outstanding;
        }
        ++candidate->capacity->active;
        ++mState->active;
        Lease lease(mState, candidate, std::move(slot));
        if (candidate->session) candidate->session->begin();
        lease.started_ = now;
        return lease;
    };
    const bool pinned = slot && slot->outstanding;
    const auto limit = pinned ? std::size_t{1} : size;
    std::optional<std::size_t> backup;
    bool cooling = false;
    for (std::size_t inspected = 0; inspected < limit; ++inspected) {
        const auto index = (start + inspected) % size;
        const auto& candidate = mState->configured[index];
        if (!worker) mState->next = (mState->next + 1) % size;
        if (candidate->session ? !candidate->session->available(now) : candidate->availableAt > now) {
            cooling = true;
            continue;
        }
        if (candidate->capacity->active >= mState->limits.concurrentRequestsPerEndpoint) continue;
        if (worker && !pinned && std::ranges::any_of(mState->assignments, [&](const auto& pair) {
                return pair.first != *worker && pair.second->index == index && !reusable(*pair.second);
            })) {
            // Never concentrate retries on an untested proxy. Its first
            // request may still be waiting for a CONNECT response.
            if (candidate->delivered &&
                (!backup || candidate->capacity->active < mState->configured[*backup]->capacity->active))
                backup = index;
            continue;
        }
        return reserve(index);
    }
    // A worker can outlive its proxy. When the pool shrinks, prefer a spare,
    // then share the least busy healthy endpoint within the same hard limits.
    // Keep siblings on that route until the last outstanding part is released.
    if (cooling && backup) return reserve(*backup);
    return std::nullopt;
}

RoutePolicy::Lease::Lease(std::shared_ptr<State> state, std::shared_ptr<Entry> entry,
                         std::shared_ptr<Assignment> assignment) noexcept
    : mState(std::move(state)), mEntry(std::move(entry)), mAssignment(std::move(assignment))
{
}

RoutePolicy::Lease::Lease(Lease&&) noexcept = default;

RoutePolicy::Lease& RoutePolicy::Lease::operator=(Lease&& other) noexcept
{
    if (this != &other) {
        complete(RouteOutcome::cancelled, {});
        started_ = other.started_;
        mState = std::move(other.mState);
        mEntry = std::move(other.mEntry);
        mAssignment = std::move(other.mAssignment);
    }
    return *this;
}

RoutePolicy::Lease::~Lease()
{
    complete(RouteOutcome::cancelled, {});
}

const ProxyEndpoint* RoutePolicy::Lease::endpoint() const noexcept
{
    return mEntry ? &mEntry->endpoint : nullptr;
}

bool RoutePolicy::Lease::active() const noexcept
{
    return static_cast<bool>(mState);
}

RoutePolicy::TimePoint RoutePolicy::Lease::complete(RouteOutcome outcome, TimePoint now, std::uint64_t bytes) noexcept
{
    auto state = std::move(mState);
    auto entry = std::move(mEntry);
    if (!state) return TimePoint::min();

    std::lock_guard lock(state->mutex);
    --state->active;
    if (auto slot = std::move(mAssignment)) {
        --slot->outstanding;
        if (outcome != RouteOutcome::completed) slot->completed = false;
    }
    if (entry) {
        --entry->capacity->active;
        if (needsProxyCooldown(outcome)) entry->delivered = false;
        else if (outcome == RouteOutcome::completed && now >= entry->availableAt) entry->delivered = true;
        if (entry->session) {
            const auto elapsed = now > started_ ? std::chrono::duration_cast<std::chrono::milliseconds>(now - started_) :
                                                 std::chrono::milliseconds{0};
            entry->availableAt = entry->session->end(outcome, elapsed, now, state->limits.proxyCooldown, bytes);
        } else if (needsProxyCooldown(outcome)) {
            const auto deadline = TimePoint::max() - state->limits.proxyCooldown;
            const auto availableAt = now >= deadline ? TimePoint::max() : now + state->limits.proxyCooldown;
            entry->availableAt = std::max(entry->availableAt, availableAt);
        }
    }
    return entry ? entry->availableAt : TimePoint::min();
}

} // namespace mb2::smartproxy
