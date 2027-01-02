# MegaBasterd2 user guide

<div align="justify">

[Getting started](getting-started.md) / [Build from source](../README.md) / [Recovery and limits](#preview-limits) / [Common questions](#common-questions)

## Feature overview

| Area | What you can do |
| :--- | :--- |
| [Downloads](#downloads-and-folders) | Extract MEGA and MegaCrypter links, open DLC containers, select files in a folder tree or watch a folder for TXT link lists. |
| [Streaming](#streaming) | Play individual videos or numbered parts through a local URL. |
| [General proxy](#general-proxy) | Test a profile and choose which services use it. |
| [SmartProxy](#smartproxy) | Test saved routes, understand rankings and cooldowns, and export working proxies. |
| [Uploads](#uploads-and-automatic-allocation) | Choose a destination or let MegaDoctor find space. Distribute large folders, split individual files and send an optional SHA-1 checksum with the first part. |
| [Transfers](#transfers-and-queue-recovery) | See sizes, progress and speeds per transfer. Monitor both directions from the tray, reorder jobs and pause individual transfers. |
| [MegaDoctor](#megadoctor-accounts-and-files) | Import and back up accounts, search saved drives, manage files and public links, and read Mail.tm inboxes. |
| [Video metadata](#uploads-and-automatic-allocation) | Review resolution, HDR and audio tracks before uploading. Copy file details and links, or attach a metadata TXT file. |
| [Split and join](#split-and-join-files) | Work with large files locally or join downloaded parts automatically. If a SHA-1 check fails, the app keeps the parts, the checksum and the joined file. |
| [Automation](#automation) | Run commands or send webhooks for quota, downloads, uploads, all transfers, account checks and searches. |
| [Desktop](#desktop-history-and-preferences) | Change languages, preview translations, adjust zoom, configure tray notifications and check for updates. |
| [History](#history-and-retries) | Find earlier results, copy links and retry interrupted transfers. |

## Transfers and queue recovery

- Switch between Downloads and Uploads inside Transfers. Returning from another section restores the last tab in Transfers and Settings for the current session. Each tab has independent pause and resume controls. Cancel all jobs in the current direction with confirmation. Copy available original download links in display order, skipping duplicates.
- Hover over the tray icon for active transfer counts and combined speeds in each direction. On Windows, hover over the app icon itself, including inside the hidden-icons panel. Hovering over the arrow alone does not open the transfer card. Desktops that handle tray tooltips themselves can show a text summary.
- Drag pending uploads into position, move one to the front, remove it or cancel the batch. Right-click a running or pending upload to copy the account email or open that account. You can add batches while an upload is running or paused.

### Queue controls

- Freeze new downloads and uploads independently under Settings → Downloads and Settings → Uploads to review them before dispatch. Start an individual frozen item from its row or choose **Unfreeze all** to release frozen jobs in the current tab. Active transfers keep running. Manual holds, global pauses and saved uploads waiting for confirmation stay in place. Frozen uploads retain their individual holds across session loss, reordering and restarts. Resuming pending jobs for an account skips frozen and interrupted siblings. If saving the release fails, the affected uploads remain frozen. Older profiles without per-upload flags still require explicit confirmation to resume saved uploads. Both switches start off on a new profile.
- Queue up to ten concurrent downloads, with three by default. Pause an active transfer or all downloads, hold individual jobs, drag a row to preview its new position before dropping it and keep the order of stored pending downloads across restarts. Active downloads keep running. Moving finished results changes their order for this session. Pending links use the system credential vault when available.
- Choose simultaneous transfers and bandwidth limits separately for uploads and downloads. The MEGA SDK controls its own connections, including downloads routed through SmartProxy. Older manual connection settings are ignored. Active rows show measured data connections. A slot reserves work and can be waiting for DNS, a connection, disk access or a retry. The counter can read zero during those waits. For WebSocket uploads, it counts open connections carrying data that MEGA has yet to acknowledge. Two files can share one connection, so adding their counters can overstate the folder total. Downloads count distinct curl connections with active data requests, including RAID requests. MegaCrypter counts established data streams on its own workers.
- Both transfer tabs display aggregate speeds. Individual rates smooth short bursts, and the totals add those same rates. Paused and completed transfers stop contributing immediately. Each direction has its own global speed limit in KiB/s. Use zero for unlimited throughput.

### Reconnect or restart

- Under **Settings → Downloads**, **Reconnect stalled downloads** is on by default. Change the timeout from 1 to 60 minutes (default 10) or turn it off. A download that receives no data for a full interval gets one reconnect request, even if it has yet to receive its first byte. The timer starts over after a reconnect, a pause or a service wait. Partial MegaCrypter ranges count as progress. When diagnostics are enabled, automatic reconnects record the task number and timeout.
- Reconnect a stalled download from its row. With multiple active downloads, use **Reconnect active downloads** to reconnect them together. Paused downloads, uploads and waiting jobs stay untouched. MegaCrypter requests continue from the last complete chunk in each range. The MEGA SDK manages its own chunks and retry timers. This action works within a running transfer.
- Retry failed or cancelled downloads from their row. A new attempt keeps the original destination and any SmartProxy requirement. If saving the retry fails, the original saved download remains available with its resumable data. Open the download folder from the same row. The profile keeps this information for new visible results with a saved link. For a legacy result with a saved link but no destination, confirm the current folder and route before retrying.
- Retry a failed or cancelled upload from its row, including after a restart. The failed attempt stays available until its replacement is saved to the encrypted upload queue. If saving fails, the original stays available to retry. Review the original account and destination before restarting the file, folder or exact numbered part. When free space is known, the queue checks that the remaining bytes fit after other reservations. Confirmed folder members do not count twice. The worker checks the source again. A new attempt starts private and respects the global pause. Other held jobs stay on hold. Each attempt keeps its own history entry.
- Restart an active file or part from its row after confirming the account, target and link settings. The scheduler checks the source again and waits for cancellation before restarting. A late successful upload, an uncertain result or a separate cancellation prevents the reset. Folder uploads and cloud imports keep their individual retry action after they stop.
- Recover pending uploads after exit or session loss. A local encrypted journal keeps the order, assigned account identity, destination handle and source metadata. Sign in to the original account and resume its waiting items from Uploads. Review each interrupted item before continuing.
- After a file or split part is published, the app records its exact MEGA handle before creating previews or sharing links. If the app exits with that receipt still in the queue, resuming checks the owner, handle, parent, name and size without uploading again. An interruption before publication or receipt storage can still require a restart or manual review.
- For folder uploads, the journal also stores the exact node handles confirmed by the SDK. After a restart or cancellation, the client checks the original tree and uploads only the remaining files. Changed local metadata, replaced or moved nodes and unexpected remote children stop recovery.

### History and retries

- **Keep finished transfers in the list** is off by default in both **Settings → Downloads** and **Settings → Uploads**. Enable either independently to keep completed, failed and cancelled items visible for the session. **Clear finished transfers** clears only the current tab. History and retry actions stay available.
- Right-click a completed upload and choose **Delete from MEGA**. The app connects to the owning account if necessary and shows the current name for confirmation. Deleting a folder permanently removes its contents. A red **Deleted from MEGA** label remains in History after verified deletion. Local files are untouched.
- History shows final outcomes with direction, provider and retry actions. Scroll to load older results in groups of 250.
- When a link lookup takes longer than 300 ms, a single progress dialog covers the entire selection, including any required sign-in. Cancel or press Escape to stop the lookup and keep the clipboard unchanged. A login already in progress continues. Cancelling cannot undo a publication already accepted by MEGA.
- Select completed uploads and downloads in History and press **Copy** to collect their available public links in history order. Each selected entry keeps the same details as its individual copy action, even for repeated links. A private upload is never made public by batch copying. The selection checkbox covers loaded entries. With no selection, copying all download links includes available originals from older pages, even before scrolling.
- Right-click a result or use **More actions** to find the exact node in MegaDoctor, copy the address or copy a public link. Copying stays on the current page. After a restart the app can reconnect the matching imported account and look up the exact node through the SDK. A private node needs confirmation before publication.
- **Clear history** keeps ongoing transfers and completed files. It removes saved download links and unclaimed temporary blocks after confirmation.
- Open the destination folder or view and copy an available original download link in History. Saved links remain in the system vault while either view needs them. Private account downloads have no original public link.
- New results retain an opaque account reference and a remote node identifier for navigation. An account must still be known locally to resolve its address. No public URL, account password or key is stored in this reference.

### Choosing transfer settings

| Setting | What it controls |
| :--- | :--- |
| **Simultaneous uploads** | Run 1–10 jobs at once (default 3), including jobs on the same account. |
| **Simultaneous downloads** | Run 1–10 download jobs at once (default 3). |
| **Speed limit** | Share the selected bandwidth between active transfers in each direction. Zero allows unlimited speed. |
| **Automatic allocation** | Which accounts have enough room. Space checks can run concurrently, independently of the transfer limits. |

An **unsplit folder** occupies one queue position. MegaBasterd2 can prepare up to six files in parallel, subject to other active uploads. The SDK decides when to send blocks from each file. Several files may share a connection.

Each file counter shows open WebSockets carrying unacknowledged blocks for that file. The folder counter counts each connection once, even when it carries blocks from two files. Idle sockets and control requests are excluded. Local thumbnail generation and preview attachment can overlap other uploads.

To distribute a folder across accounts, enable **Automatic allocation** and **Split folder**, then turn off **Keep all items in one account**. MegaDoctor preserves relative paths. Adjust the subfolder size limit in **Settings → Uploads**. Use **Split file** for individual files that exceed the space available on any one account.

## Downloads and folders

- Paste saved MegaBasterd 8.x file references (`#N!node!fileKey###n=folder`) in **New download**. The original folder must still be shared and contain that file. When a batch fails, consecutive positions with the same error are grouped. MEGA error -9 means the requested resource was not found. A shared folder can still exist after individual files have been removed or replaced. This starts a new download and does not migrate partial Java downloads.
- **Sharing scope:** Copying an original folder URL can give the recipient access to the whole shared folder, even when the URL selects one file or subfolder. To share only a file you own, create a public link for that file in MegaDoctor. A Java `#N!` reference carries the file key only. Keep both types private.

- Choose **+ New download** or press **Ctrl+L** to open a multiline draft without taking space from the queue. Drag the **New download** title to move the editor inside the main window. Drag the edges or corners to resize it. Long lists scroll within the text area.
- Paste plain text containing MEGA (including mega.app) or MegaCrypter links, up to four layers of standard or URL-safe Base64 containing MEGA links, browser extension links, selected MEGA subfolders and files, or MegaDownloader links. Drop additional links into the same draft. Review the destination and SmartProxy choice before adding it. The SmartProxy setting is a default for new drafts. Change it in either the editor or the folder tree for this batch only.
- The same local parser handles drops and optional clipboard detection. It recognizes URL-encoded and Base64-wrapped MEGA links as well as explicit MEGA destinations in redirect URLs. No redirect service is contacted.
- In **New download**, select **DLC…**, drop local `.dlc` files on Downloads or paste `dlc://` entries and choose **Open DLC**. After confirmation the app requests a key from JDownloader over HTTPS for each distinct container identifier. The file contents, draft and account credentials stay local. Review extracted links and press **Add** to queue them. Cancelling the lookup or receiving an error preserves the draft. The editor accepts up to 32 files per selection, 2 MiB per file and 8 MiB per batch. A valid response from the external service is required.
- Under **Settings → Downloads**, enable **Watch a folder for TXT files with download links**. Choose a dedicated, trusted folder outside Downloads. The app checks its top level every 30 seconds by default (5–3,600 seconds). Save UTF-8 `.txt` files of up to 2 MiB. Automated tools should rename each file to `.txt` only after writing it. The watcher takes entire linked folders and respects your account, SmartProxy and freeze settings. Once all entries are saved, it moves the input to `processed/`. Failed inputs stay in place. The watcher is off by default. After importing settings or restoring a full profile, review the folder and enable watching again.
- Enable clipboard detection in Settings to collect new links locally. It defaults to off. Inserting a detected link into the editor does not start a download.

### Folders and destinations

- Review public folder links as a tree. Use the checkboxes to select branches and files, **Keep selected** to trim the tree, or right-click an entry to keep just that branch. Restore the full tree without reconnecting. Under Settings → Downloads you can opt into adding entire folders directly to Downloads. A batch that cannot be read in full still opens for review.
- Reopen a folder using a saved listing from the last 24 hours or reload it from MEGA. Settings → Downloads can force a refresh every time. Automatic downloads always request a fresh listing. The app encrypts cached listings using the folder link, keeps separate copies for selected branches and checks current node membership before downloading.
- On Linux and macOS, **Settings → Downloads → Allow group access to decrypted partial downloads** is off by default. Enable it only if you trust every group with access to all download and temporary folders. Inherited permissions such as 0770 can let other group members read, change or delete decrypted data. On filesystems with per-directory permissions, recovery requests 0700, requires ownership and rejects access for others. Filesystems such as exFAT may instead apply the same permissions to the whole volume. Anyone with access to that volume may be able to read partial files. The setting applies to existing and new recovery folders and resets on profile import. Finish or pause transfers before changing it. Disabling it can prevent resuming or clearing group-accessible partial downloads until their permissions are private again.
- For inherited ACLs, bind mounts and persistent partial files, see [NAS and Docker troubleshooting](docker.md#troubleshooting-partial-downloads-on-a-nas).
- Choose a temporary folder for new downloads in **Settings → Downloads**. By default the app stages each file next to its destination. Partial downloads and recovery records go directly into the selected folder, including on external drives. If the folder becomes unavailable, reconnect it and retry. Existing partial downloads from the previous cache are imported on resume. Changing this setting leaves queued downloads and retained MegaCrypter blocks in their original location. On Linux and macOS, a note below the active folder setting indicates when volume permissions may expose partial files to other users. Choose a trusted local folder. Temporary files contain decrypted data. A transfer across volumes requires space for the file on both drives until publication.
- Use the folder button beside SmartProxy in Downloads or in the folder tree to change the destination for one batch. The next batch uses your normal download folder. Adding links never opens the destination picker automatically.

### Accounts and permissions

- Choose a connected account under **Settings → Downloads → MEGA download account**, or override it in **New download**. Anonymous access is the default. The SDK uses that account to inspect and download MEGA files and selected folder items. Streaming uses the default download account. If it disconnects, refresh that account in MegaDoctor to continue. Only its identifier and label accompany the protected link. MegaCrypter metadata requests are anonymous.
- To use a MEGA account with MegaCrypter, enter the exact hostname in **Settings → Downloads**, review the warning and authorize it. The permission applies to any account selected for downloads or streaming. Only authorize trusted services. They receive the MEGA session ID (SID) in HTTPS download URL requests, including renewals, and may use your session and quota. Subdomains require independent consent. A reminder appears below the list while any domain is authorized. Redirects are disabled. Unapproved links added to a batch stay anonymous. Revoke a domain to prevent future SID requests. An already issued data URL may continue working. Revoking permission cannot invalidate an SID already shared. End the corresponding MEGA session to invalidate it.

### Service waits and recovery

- When MEGA asks downloads to wait, the queue displays the reason and the local retry time. Pending transfers for the same service respect the wait across restarts. A MegaCrypter API delay applies to that provider. Anonymous links, anonymous folder items and MegaCrypter share the direct quota deadline. SmartProxy can continue on other eligible exits. Downloads bound to a MEGA account share the storage wait of that account with its private downloads. Manually held and frozen rows stay on hold.
- Download selected private files or entire folders from the MegaDoctor tree into the configured download directory. Overlapping selections are deduplicated and empty folders are preserved. Downloads use the originating account's profile, the global download limits and the Downloads queue. The credential vault stores a node reference for retries, never the temporary SDK authorization. Reconnect the original account in MegaDoctor after a restart. No public links are created.
- Resolve MegaCrypter metadata and temporary URLs through its own API. Protected links prompt for a password. One worker streams continuously. Multiple workers fetch parallel ranges of up to 20 MiB. Both modes decrypt one SDK chunk at a time, retry from the first incomplete chunk and check the final MEGA integrity code before publishing.
- Resume saved MEGA and MegaCrypter downloads after closing the application or losing power. The client verifies complete chunks from every slot and requests only the missing or damaged ranges. **Settings → Downloads → Keep downloaded blocks when cancelling** is on by default. Choose **Retry** on the cancelled row to reuse its data. Confirming removal from History discards that transfer’s saved link and temporary blocks, leaving the destination file intact. If a retry already claimed them, its blocks stay with the new job. If the temporary drive is offline, cleanup resumes on a later start.

## Streaming

Open **Streaming** in the sidebar. Paste text containing public MEGA or unprotected MegaCrypter file links. Titles, sizes and unrelated text are ignored. Each independent video gets its own local URL and copy button. Numbered `.partN-M` files with the same base name are grouped and sorted even when other videos are pasted between the parts. Use raw splits of one video, since the server does not unpack archives or remux independent videos.

The [download account](#accounts-and-permissions) also applies to streaming. **SmartProxy** routes only anonymous video data. When selected, an anonymous stream needs an eligible route. Metadata follows the general connection settings.

The server listens on the local machine only. Choose a local port (default 8181) and a read-ahead buffer (default 64 MiB shared across active requests). Choose **Start streaming** and copy the local URL into the player’s network stream dialog. The server supports HEAD, GET and single byte ranges, including suffixes and seeks across file boundaries. The meter shows queued video data across requests. Up to 32 workers read ranges concurrently. Each connection also needs transport buffers and SDK resources. On Windows, the tray card shows Streaming and the active reader count while the server is enabled. The player has its own buffer. Stop streaming to close the listener and invalidate the URL.

### If playback does not start

- Open the copied URL as a network stream on the same machine. Inside Docker, `localhost` belongs to the container. A player on the browser device cannot reach that address directly.
- Stop streaming before editing the input. If the port is busy, choose another available port, restart streaming and copy the new URL. Previous URLs expire when streaming stops.
- For a failed multipart video, check the base names and numbering. Try one complete standalone video to distinguish problems opening the source from problems with the parts.

## General proxy

In **Settings → General**, save a named HTTP, HTTPS, SOCKS5 or SOCKS4a endpoint, select the profile and scope, then choose **Apply**. The yellow PROXY label shows which route new requests use. Downloads and uploads have separate indicators on their tabs. Saving a profile does not activate it. Active transfers retain their previous route. A new player request uses the new streaming route. Passwords use the system credential store. Re-enter a saved password when editing a profile. Choose the direct connection to disable the profile.

Choose **New** or **Edit**, then **Test** to check HTTPS access to mega.nz with the current form values. You can cancel the check without applying the profile. The general proxy test uses the SmartProxy timeout and leaves its ranking unchanged. It does not create or download a test file. To reuse a saved password, leave the server, port, user and protocol unchanged. SOCKS5 uses remote DNS. SOCKS4a accepts a user ID without a password.

The **General proxy** section starts collapsed. Expand it in General settings to view or edit the connection. Collapsing the section leaves routing unchanged. New profiles start with routing disabled. Choose **Downloads**, **Uploads**, **MegaDoctor**, **Streaming** and **Misc** independently. **ALL** locks all five switches on until you switch it off, then restores your individual choices. Misc uses libcurl with or without a proxy for updates, mail.tm, automation HTTP requests, DLC requests and remote proxy lists. Account sign-in and browsing follow MegaDoctor. When uploads need a different route, each job opens a separate SDK session using the signed-in account.

For eligible anonymous download and streaming data, [SmartProxy](#smartproxy) takes priority when enabled.

## SmartProxy

Open **Settings → SmartProxy**. Use only proxies you are authorized to use. The [general proxy test](#general-proxy) checks a single profile separately.

### Add and refresh proxies

**Add proxies** opens a blank form. Choose what to add. Existing entries are kept.

- **Single proxy** lets you select HTTP, HTTPS, SOCKS5 (remote DNS) or SOCKS4a. Enter the server and port. Type optional credentials directly. SOCKS4a accepts only a user ID.
- **Paste proxies** accepts one address per line. AUTO reads each line independently. For example, `https://` selects HTTPS and `socks://` selects SOCKS5 with remote DNS. Bare `host:port` entries default to HTTP. Turn AUTO off to choose another default. Explicit schemes still take precedence.
- **Import TXT…** reads a file in the [list format](#proxy-list-format).
- **Remote lists** accepts one public HTTP or HTTPS URL per line. Prefer HTTPS because plain HTTP lists can be modified in transit. **Save and refresh** adds the lists and downloads their contents.

**Edit remote proxy lists** shows the saved URLs. Change a URL or remove its line, then save. **Read remote lists when MegaBasterd2 starts** is on by default and applies to all saved lists. Turn it off to start from the cache. **Refresh proxies** reloads up to eight sources at once and keeps cached entries if a source fails. This does not run a connectivity test. Results are retained for unchanged proxies. Permanently blocked proxies stay visible when a subscribed list rotates them out, so a later refresh cannot silently unblock them. **Remove all proxies** clears the catalog, but saved sources can repopulate it.

### Choosing a protocol for each remote list

In **Add proxies → Remote lists** and **Edit remote proxy lists**, the URL tells MegaBasterd2 how to download the list. The protocol setting tells it how to use the proxies inside. A list downloaded over `https://` can contain SOCKS5 proxies.

Each row has its own protocol selector and a single-line URL field. Click **+** on the last row to add another list. Paste multiple lines into an empty field to create one row per URL. Use the trash button to remove a row. Changes take effect when you choose **Save and refresh**.

Choose **SOCKS5** for a SOCKS5 list of bare addresses, **SOCKS4a** for a SOCKS4 list, or **HTTP** or **HTTPS** as appropriate. Leave **AUTO** selected for lists with explicit proxy protocols. Changing one selector leaves the other rows unchanged.

For example, paste these four lines together, replacing the example URLs with your own.

```text
socks5h https://example.org/socks5.txt
socks4a https://example.org/socks4.txt
http https://example.org/http.txt
https https://example.org/https.txt
```

Use exactly `socks5h` for SOCKS5 with remote DNS and `socks4a` for SOCKS4a. Choose **Save and refresh**. Each list keeps its default for future refreshes. An entry such as `192.0.2.1:1080` in the first list will use SOCKS5. An explicit protocol on a proxy always takes precedence.

**AUTO** uses HTTP for bare addresses when the list has no prefix. It cannot infer the type from a filename or port and does not test the proxies. A mixed list of bare addresses needs a protocol on each entry or separate lists by type.

**Edit remote proxy lists** restores each saved selection beside its URL. Keep each URL unique. To change the protocol of a saved list, edit its row.

### Proxy list format

- In **Paste proxies** and in the contents of **Remote lists**, mix anonymous entries with `host:port:user:password` or `user:password@host:port`, one per line. An explicit scheme goes first. Use the first form for passwords containing `@` or `:`. Pasted text is visible while editing. Pasted credentials are stored in the native credential store. If both ends of a line could be a destination, use the Base64 format below.
- For authenticated remote lists, put the credentials in the file, never in the subscription URL. Use a trusted HTTPS source. HTTP exposes the list contents in transit. Remote credentials are encrypted in the cache using a key held by the native credential store. Each credential is bound to the list URL and proxy address. Unavailable credentials cannot be used for anonymous fallback on that row. A refresh replaces changed credentials. Manual entries win over matching remote entries. TXT exports contain addresses only.
- Bare `host:port` selects HTTP CONNECT in AUTO mode. Use `https://` for TLS to the proxy and `socks5://`, `socks5h://`, `socks://` or `*` for SOCKS5 with remote DNS. SmartProxy normalizes all three SOCKS5 prefixes to `socks5h://`, including saved addresses and cached lists. Duplicate addresses are shown once. Both `socks4://` and `socks4a://` use SOCKS4 for IPv4 destinations and SOCKS4a for host names. An optional SOCKS4 user ID is written as `@base64user:` with an empty password. A nonempty password is rejected because SOCKS4 has no password field. For an authenticated proxy, append `@base64user:base64password` to the address. Base64 is reversible, so protect the original file.
- In **Advanced settings**, set the refresh interval (default 60 minutes, 0 disables periodic refresh only), connection timeout (1–120 seconds, default 15) and maximum block duration (1–3,600 seconds, default 300). Choose random or ordered selection among equally ranked proxies. **Restore defaults** inside this dialog resets only its fields. Select **Save** to apply them or **Cancel** to discard them.

### Test and export proxies

1. Set the number of parallel checks (1–100, default 20). **Test blocked proxies** is off by default. Enable it to retry failed or suspended routes. **Block proxies that fail the test** is on by default. Every completed failure, including a MEGA quota or service error, blocks the proxy indefinitely. The block survives restarts, refreshes and ranking resets. Remove the proxy, use **Unblock proxies**, or enable **Test blocked proxies** and pass a new test to clear it. Turning off automatic blocking affects future tests only. Bulk tests respect active timed quota waits.
2. Select **TEST** to check the saved list. Skipped routes take no worker slot and keep any previous failure indicator. **Cancel** keeps completed results. The button stays disabled while pending checks stop. Interrupted checks carry no penalty. Downloads can start during a test using available routes. Closing the app stops pending probes, cleans up the test file and saves completed results. Reopening does not restart the test.
3. Read the elapsed time or error for each route. **Last checked** shows the local date and time of the last completed test, including failures. A dash means no timestamp is available. Skipping, cancelling, refreshing or unblocking a route does not change this time. Results update the same ranking used by downloads. A red thumb and **Test failed** indicate that the route failed its check. Previous successful requests are historical counts. Failed proxies leave the working export immediately. Only transfers measure speed. A successful test does not guarantee available quota.

Choose **Test** on a row to check only that proxy, even if it is blocked. A passing test clears its local block. Cancelling leaves the previous result intact. The other proxies, their timestamps and the parallel test setting stay unchanged.

Each run with an eligible proxy uploads one 256-byte file named `smart_proxy_test_do_not_remove_<UUID>` to the root of the first available MegaDoctor account. An idle signed-in account takes priority. MegaDoctor can sign in to an imported account if needed. All proxies in the run use the same public link, held only in memory. When the run finishes or is cancelled, the app revokes the link and deletes the exact node it uploaded. A cleanup warning means you should check the drive for a leftover test file.

If no account is available, a dialog lets you cancel or continue with **HTTPS only**. This mode sends a HEAD request to mega.nz. A setup failure also reports that no download was tested.

For **256 B** checks, each proxy requests a fresh download URL from the MEGA API and retrieves bytes 0–255 from MEGA storage over HTTPS within one timeout. The app verifies the length and SHA-256 of the encrypted data against the expected bytes computed locally. The check sends neither the file key nor an account session. The SmartProxy tab title stays yellow while the test runs. Starting a test enables debug recording and keeps earlier entries. Match the number beside each proxy to its start and result events. The log shows the protocol, timeout, CONNECT and HTTP status, curl code, bytes, stage timings and verification outcome. A rejected CONNECT, a MEGA API error and a failed GET are reported separately. A failed download never falls back to a passing HEAD response.

The following retry rules apply to downloads and to tests with permanent blocking disabled. Expiry of a temporary wait permits retries. A failed test needs a new success before the proxy is shown as working again.

| Result | What happens next |
| :--- | :--- |
| Green | The proxy passed the indicated check (256 B or HTTPS) or completed a transfer. A successful manual check clears a previous suspension. |
| Red, timeout or dropped connection | The first delay is 10 seconds for a previously working proxy or 30 seconds for a new one. Repeated failures double the delay up to the configured maximum. |
| Red, proxy DNS failure, refused connection or access denial | The full configured block applies. |
| HTTP 407 | Check the credentials. Two independent authentication rejections suspend automatic retries (∞). Parallel failures from the same attempt count once. |
| HTTP 509 | Wait for quota recovery. Testing blocked proxies cannot override this wait. |
| HTTP 429 or service error | The service response is reported separately from proxy failures. |

Each export produces a TXT file containing the protocol, host and port, without credentials.

- **Export all proxies** includes every loaded address, even untested or blocked entries.
- **Export working proxies** shows the number of verified, unblocked entries and includes eligible proxies from previous sessions.

### Ranking and recovery

- SmartProxy ranks working proxies first for new downloads. Working proxies show one to five stars, one per 20 points rounded up. Untried proxies show a dash. Blocked and failed proxies have no stars. The internal score combines reliability over the last 16 outcomes (60 points), recent throughput (30) and confirmed successes (10). Selection discounts speed on busy routes. Cancelled requests and service limits during downloads do not count as transport failures. Rankings persist across restarts. Speed measurements expire after five minutes.
- Use **Unblock** beside **Remove** to unblock one proxy. **Unblock proxies** shows the total number of blocked routes and asks for confirmation before unblocking all of them. It clears permanent blocks and local timed waits, including HTTP 509 waits, without erasing test failures or marking failed routes as working. It cannot change the quota on MEGA. A red badge indicates a permanent block. A yellow badge counts down the remaining minutes and seconds.
- **Reset ranking** asks for confirmation and clears scores, statistics, test results and authentication suspensions. It preserves the list, credentials, active transfers and both timed and permanent test blocks.
- You can refresh or edit the list during downloads. Running attempts retain their list and routing options. New attempts use the saved changes.

### Download routing and connections

- Set a SmartProxy default for new public downloads, including folder selections. Override it per batch without changing your preference. Direct-first mode is enabled by default for new SmartProxy jobs. When the direct quota runs out, a SmartProxy job switches immediately to eligible proxies. The direct connection remains on hold for the server delay plus a configurable interval for that job (1–1,440 minutes, default 60). The next attempt after the interval can use the direct connection again if direct-first is still enabled. The interval survives a restart and does not interrupt an active connection.
- The quota notice shows the next anonymous MEGA retry while the service wait is active. API errors and rate limits do not trigger this switch. Turn direct-first off for proxy-only file data. Previously saved proxy-only downloads stay proxy-only. Changing routes reuses verified blocks even when the link is only held in memory.
- SmartProxy routes eligible anonymous file data through authorized HTTP CONNECT, HTTPS CONNECT, SOCKS4/4a or SOCKS5 with remote DNS. The SDK keeps each worker's parallel requests together. A required route never falls back to a direct connection. Optional rotation waits until all outstanding parts of a slot complete successfully and prefers a free alternative for the next block. Rate limits and quota replies do not trigger rotation.
- Direct MegaCrypter downloads use up to six workers. With SmartProxy, MegaCrypter adjusts worker count and range lengths according to progress, file size and eligible routes. It hands incomplete ranges to healthy workers.
- SmartProxy distinguishes tunnel rejection from origin failures. A broken connection can resume from the first uncommitted MegaCrypter chunk on a different eligible proxy. All downloads sharing a catalog respect the same per-proxy cooldown.
- When a range slows to a trickle, both SDK and MegaCrypter downloads consider recent successful ranges on all other eligible routes. A cooldown on another download invalidates earlier speed samples for that route. An idle spare can rescue a request that stays below 1 KiB/s for two consecutive ten-second windows with at least 64 KiB left. A smaller tail gets a third window and only qualifies for this fallback if the latest rate predicts over two minutes of waiting. Once a speed sample expires, a healthy idle route remains eligible as a spare. A configured speed cap resets the measurement. Each download permits at most one such handoff per ten seconds.
- When every eligible proxy is cooling down, queued downloads show a retry time and resume scheduling automatically. Unrelated direct downloads can still start. The debug log shows temporary route and slot numbers, API phases, CONNECT and HTTP status, curl codes and durations.
- Resumable downloads back off after HTTP 429 or an SDK connection limit. The queue respects server delays. MegaCrypter can reduce parallel requests temporarily and restore them as downloads progress. Quota waits are handled separately.

## Uploads and automatic allocation

- Open **New upload** from Uploads and drag files or folders into the large drop area below the file selection buttons. A violet border marks the drop area when it accepts the dragged files. You can also drop them onto either transfer tab. Choose a destination, search imported accounts and sign in when needed. Dropping files opens the selection for review. It does not start the upload.
- Review the selection directly in **New upload**. The dialog opens taller when space permits and stays within the main window. Drag the title to move the dialog inside the main window. Drag the bottom-right corner to resize it or double-click the grip to restore the default size and center the dialog. Scroll within the file tree to see more rows. Use **Select all** to select or clear the whole batch. Expand folders, toggle branches or right-click to keep one item with its parents. The review shows selected sizes and preserves empty folders. Both manual and automatic placement use the reviewed list, even after visiting the account browser. Files added to disk later stay out of the batch.
- Uploads keep the original spelling of local paths and use the SDK’s Unicode normalization for names on MEGA. If two selected names would become the same remote name, the planner reports a conflict before uploading them. This also applies to nested folders and split files.
- For one local folder, edit **Folder name on MEGA** in **New upload** without renaming the source. An explicit name creates a group under the destination even with Split folder enabled. Leave the field blank for the default grouping. For multiple inputs, use the batch folder field to give the group a common destination.

### Destination and allocation

- Pausing keeps the reservation for the remaining bytes. After cancellation finishes, the next automatic search can reuse that reservation. Files or parts already published on MEGA still use storage. After an uncertain write, the app checks the account again.
- **Create public links after upload** creates a link for each successfully published upload. An unsplit folder gets one folder link that grants access to its contents. Splitting a folder can produce separate links for individual files and subfolders.

- New uploads default to automatic allocation when eligible accounts exist. The planner considers imported accounts in email order, checks available space on demand and accounts for pending transfers and earlier parts in the same batch. It rechecks skipped snapshots if needed. If another job reserves space or an account becomes unavailable during planning, the app recalculates the new batch before queueing it. Existing jobs keep their destinations. Automatic allocation targets Cloud Drive roots. Initiating an upload in an account browser preserves that explicit destination.
- Open **Settings → Uploads → Excluded from automatic allocation** to edit the list of existing accounts, one email address per line. Saving an empty list includes every account again. An unknown address keeps the entire previous list unchanged. Manual destinations remain available.
- Choose Upload folder to queue an entire tree, including empty folders. **New upload** shows total size, file count and folder count, including selected roots. Uncheck a branch to compare selected totals with the full selection. Closing a branch keeps its selection. See [transfer settings](#choosing-transfer-settings) for queue and speed limits. Restart checks completed files independently, including those that finished out of order. Split folder creates a separate upload for each first-level file or subfolder. The planner can divide larger subfolders recursively while preserving their paths. Set the threshold under Settings → Uploads (20,450 MiB by default). Automatic allocation can check up to four candidate accounts in parallel. It reserves space in email order, regardless of which check finishes first. Keep all items in one account still gives each item an independent result.
- In New upload, enter an optional remote folder. A leading slash starts at the cloud root. Relative paths start at the selected folder, or at each account's root during automatic allocation. Missing folders are created as needed. The queue retains the path on restart and retry. Visiting the account browser also preserves the selected part and part size.
- By default a split folder keeps its original name on each account. Enter a destination to put its children there directly. Split files get a subfolder named after the file unless a custom path ends in a slash.

### Split files and cleanup

- **New upload → Split file** has two independent cleanup switches, both off by default. Scissors mark selected files strictly larger than the part size. The first switch removes split originals after all their parts have been written and queued. In a mixed batch it also removes each smaller or exact-size original after its own successful upload. The second removes each local part after its upload succeeds. When both switches are on, the queue waits for the full set before starting the parts. Selecting just one part protects the original. If every file fits in one part, both switches stay visible and disabled. Turn off splitting to choose whole-file cleanup instead.
- **Settings → Uploads → Double-check parts against the original before deleting it** is on by default. Selecting **Delete the original after splitting** in **New upload** shows this switch for the current batch. The second pass rereads each part and compares it byte for byte with the matching range in the original. Turning it off reduces disk reads but can miss silent corruption. Keep a backup. Write, size, source version and recovery checks still apply. The queue remembers your choice after restart. Older jobs keep verification on.
- The app suggests splitting files above the chosen threshold. Send every numbered .partN-M file or select a specific part of a single input. New upload writes parts beside the source even when both cleanup switches are off. The planner checks destination space and queue conflicts first. It checks again before accepting the batch. If the batch is rejected, the app discards only unchanged parts it created while the original is still intact. It keeps parts when it cannot verify their identity or the original has changed.
- In **New upload**, optional .sha1 generation is off by default. It reads each split source once on the planning worker and reserves the checksum and any metadata TXT with part 1 in the same account and folder. Selecting only a later part skips the checksum.

### Slow transfers and cloud imports

- Optionally reconnect a slow file upload after 30 seconds below the configured speed. The monitor permits ten reconnects per file, skips paused transfers and SDK retry periods, and observes each upload's share of the bandwidth limit. The same monitor applies to each file inside a folder. Cloud imports bypass the monitor. The default is off.
- Use Import MEGA links in New upload to copy public files and folders to a selected account or let automatic allocation place each item. Check names, file and folder counts and total size first. The SDK performs a cloud copy without downloading file contents. The queue keeps the original links encrypted, rechecks the source tree before copying and verifies the copy before renaming it. This path has been tested with local fixtures and still needs a live MEGA check.

### Video metadata and previews

- Drop one or more local videos into **New upload**. FFprobe checks each file in the background. Resolution and HDR badges appear between the file icon and its name. Badges follow the video into the queue and remain visible during upload and pause. When adding previously split video files, each numbered part can use the matching part 1 header in the same folder, even if only a later part is selected. Open Video metadata to inspect or copy container, stream, tag and chapter information. Windows and Linux include FFprobe in the application. Analysis runs in the background. Pending uploads keep the formatted video report in the encrypted queue so that split parts retain their metadata after a restart. History retains detected badges for completed, failed and cancelled uploads after restarting or dismissing the queue item. Cancelling before analysis finishes can leave a row without labels. Copying one or more public links from History preserves these labels as a prefix such as `[2160p] [Dolby Vision]`. Older retryable uploads can display labels if their encrypted retry data still contains them. The app does not infer video formats from filenames. Unreadable or unsupported media can still be uploaded as ordinary files.
- Create square thumbnails and proportional previews for photos and videos in single-file and folder uploads. The app attaches JPEG attributes through the SDK after publication. Settings → Uploads can turn this off. The bundled FFmpeg decodes video frames. Split parts are skipped.
- Copy available video metadata from the upload row menu, including after completion. The live report is shared across parts and cleared when the results are discarded or the app exits.
- Enable **Upload metadata as TXT** in **Settings → Uploads** or for a video in **New upload** to include a UTF-8 report. It follows the video or its first scheduled part, including videos directly inside a split folder. Automatic allocation reserves their combined size. A selected TXT takes precedence. Reports are saved in the encrypted queue and staged in a temporary directory, never beside the video. This option defaults to off.

### Sharing uploads

- New uploads create public read-only links by default. Anyone with the link can access the item. A reminder appears below the public link setting when it is on. Turn this off in Settings or for an individual batch in New upload. Copy individual links or all available upload links in Uploads. The encrypted queue remembers the choice, while the result links themselves stay in memory until removal, local revocation, sign-out or exit. A failure to create a link leaves a successful transfer complete.

## Split and join files

- Use **File tools** in the sidebar to split local files into numbered .partN-M volumes or join them by choosing any part. The optional .sha1 file covers the whole original and is generated during the split. A missing checksum is fine. A mismatch displays a red warning and keeps the joined file, every part and the checksum. Manual cleanup is off by default and resets when you change the input or leave the page.
- Under **Settings → Downloads**, automatically join completed sets and optionally delete the downloaded parts after verification. Both switches default to on. Only successful downloads tracked in history for the same folder, file name and part count qualify. No folder scan is involved. Automatic cleanup leaves the .sha1 file alone. Cleanup verifies the staged output byte for byte, rechecks the inputs and requires successful publication without overwriting existing files.
- History includes manual splits, manual joins and automatic joins. It saves outcomes and reasons separately from the transfer queue. The optional debug log records the operation type, failure code and count without file names or paths.
- Local split and join use bounded buffers. Windows uses sequential native I/O and can clone aligned ranges on supported volumes when no checksum computation is needed.

## MegaDoctor accounts and files

- Open MegaDoctor to review the account table and the resizable file tree together. Select a row to browse its saved contents without signing in. Search by file or folder name or paste a list of public links. Each saved account is scanned once per search, using only the public identifiers. Check several results to copy paths or reveal them together in the account tree. Across accounts, you can copy the distinct email addresses. Temporary sessions keep their tree in memory until sign-out. Passwords stay hidden until explicitly revealed.

- Right-click an item or use its **…** button for the same actions. **Open folder in MEGA** opens the containing folder in the connected MEGA account. For a folder, **Open folder** enters it directly. You can browse from there or upload to that location.

### Import and back up accounts

- Use **Import accounts** for one or more existing accounts. Paste one `email#password` entry per line and edit before confirming. The editor displays the entered text. Closing it clears the draft and undo history. Only the first valid entry for each new email is added. New accounts are saved in the system credential store by default. Turn off **Remember passwords** to use them for this session only. If saving fails, the dialog stays open for a retry. Importing does not sign in.
- Update passwords for existing signed-out accounts in the **Import accounts** paste window. Changes are opt-in and limited to this device. The app preserves cached files, free space and allocation exclusions, and removes saved sessions for changed persistent accounts. Temporary accounts stay in memory. MEGA account passwords are unchanged on the server.
- Choose **Import accounts → Import from MegaDoctor** to import existing accounts, allocation exclusions, node paths, public handles and free space from a plain or password-protected MegaDoctor profile. For protected profiles, enter the original MegaDoctor master password when prompted. It is used in memory for that preview only. Import trusted profiles only. The original Java format has no authentication tag. Mixed formats, invalid records in the serialized structure and invalid padding stop the preview. The preview skips duplicate addresses and does not sign in.
- The MegaDoctor importer opens five named files read-only and rechecks them before saving. One authenticated encrypted index uses a random key in the system credential store. MEGAcmd sessions, transfer queues, logs and settings remain outside the import. Unknown used and total space remain blank until an SDK refresh.
- Use **Export accounts** under **Import accounts** in MegaDoctor. It exports the checked rows or, if none are checked, all matching accounts with an available password. Clear the search to export the full list. Choose a separate password and a new file name ending in .mb2accounts. The encrypted file contains only addresses and passwords. Keep the backup password separately. It cannot be recovered from the app. **Import accounts → Import encrypted file** shows how many new accounts can be restored. Existing addresses are skipped. Restored accounts are saved on this device by default. Turn off **Remember passwords** for a temporary restore. This operation never signs in or contacts MEGA.

### Sign in and check accounts

- To refresh a saved login, open the signed-out account, enable **Save or renew the session on this device** and sign in. The switch is off by default. A fresh sign-in and a restored session both check the address and the known account identity before private downloads can use the session or the local drive copy can change. A failed verification leaves the previous saved login in place.
- Choose **Check accounts** to refresh the marked accounts or, if none are marked, the filtered list. A single account starts immediately. For multiple accounts, review the scope and optionally check only those without a known space value or with a changed password. The check reuses open or saved MEGA SDK sessions. If a saved session is missing or expired, it uses the imported password for a temporary session and requests logout afterwards. Accounts requiring a verification code keep their cached data.
- Stop between accounts and review counts by outcome. When a batch has mixed results, pick a group to view its accounts and copy only that group’s report. Select **All accounts** for the full report. Reports exclude passwords. When MEGA returns an SDK error, the report and optional diagnostics include its numeric code. Optional exit requires every check to succeed and no pending transfers.
- After an uninterrupted check, review **Clear expired sessions** to remove saved sessions explicitly rejected by MEGA. Removal requires confirmation and only applies to the same rejected token on this device. Missing credentials, connection failures and changed sessions are skipped. Accounts, passwords and cached drive listings remain available.
- Sign in to existing accounts with MFA, optionally store a session, and browse each Cloud Drive. Select or drop multiple files to upload them through the SDK. With **Automatic allocation** off, select a destination and start the upload. The app connects that account, prompts for a verification code only if required and keeps the selection on failure. Cancelling during sign-in discards the upload request. Files can upload concurrently within one account or across several accounts. Pause and cancel from the transfer list.

### Search and manage files

- Use Ctrl+F in MegaDoctor to search by email, navigate matching accounts in either direction, filter available accounts, sort by email or free space and refresh account data. Select multiple accounts to copy their email addresses or remove signed-out imports. The total includes the last known free space of offline accounts and suppresses duplicates.
- Offline searches return up to 500 matches from saved Cloud Drive snapshots. Each snapshot holds up to 500,000 nodes and 64 MiB of names. Each encrypted snapshot includes update time, storage, parent relationships, sizes and public handles. The drive tree and search results include folder totals for the current files in the SDK snapshot. The root lists larger entries first. Imported MegaDoctor folder sizes are retained when available. A dash means the size is unknown. The per-account key lives in the system credential store. Snapshots exclude link keys and file contents. A successful refresh replaces the previous snapshot atomically. Removing the import also removes its snapshot and key. Automatic allocation requests live space.
- Create folders in Cloud Drive. Double-click to enter a folder, or use the context menu to rename an item or copy its name or path. The SDK checks the parent, original name and ownership before a rename.
- The tree menu works with a cached or connected account. Remote actions connect on demand and recheck the selected items before continuing. Choose **Delete** to move items to the Rubbish Bin. Review the account and paths before confirming. **Permanently delete** bypasses the Rubbish Bin and includes the contents of selected folders. Cancelling stops further requests. Items already removed cannot be restored. Copy or move siblings to another folder or account. A cross-account move verifies the copies before moving the originals to the Rubbish Bin.
- **EMPTY ACCOUNT** is available from the context menu of one account and from its tree menu. It is a permanent operation limited to Cloud Drive and its Rubbish Bin. It requires two confirmations and revalidates the reviewed contents. It excludes the backup Vault. A remote error or cancellation can leave partial changes.
- Select files and folders in Cloud Drive to create or revoke public links. Check the names and account before confirming. The account link button copies all active public links from the signed-in Cloud Drive. Clipboard text includes decryption keys. The link detector ignores these copies.
- Create or revoke public links from the account menu, or select several signed-in accounts in the MegaDoctor table. Review the number of affected files and folders per drive before confirming. The operation leaves the clipboard unchanged. Stopping prevents further requests and keeps completed changes.

### Mail, browser and recovery keys

- For existing [Mail.tm](https://mail.tm/) mailboxes, select accounts and right-click a selected row, then choose **Read emails**. The app fetches the provider’s public domain list without sending account names. An unlisted domain can still belong to an older mailbox. Open each mailbox with its own password or explicitly choose **Use saved password** when both services use the same credentials.
- Choose **Opened inboxes** to read the authorized mailboxes together, grouped in selection order. The button counts opened and selected mailboxes. The reader processes two inboxes concurrently and limits combined output to 8,388,608 UTF-16 code units. **Copy all** copies the plain-text result. Closing the dialog discards its temporary tokens and message text. Mailbox requests follow the general proxy when **Misc** or **ALL** is enabled.
- Right-click an account and choose **View in browser** to open that account in a private MEGA window. This uses a separate web session from the SDK. It requires a working sign-in. Close the window to discard local browser data.
- Use the account menu to view a recovery key after confirming the signed-in account’s password. The key hides on focus loss or after 30 seconds. Complete personal data exports on MEGA. Opening a browser window does not confirm that an export completed.

### Local accounts and resets

| Action | Effect |
| :--- | :--- |
| **Settings → General → Restore defaults** | Resets general preferences. Keeps accounts, queues, history, SmartProxy and automation. |
| **MegaDoctor → Remove all local accounts** | Closes the app and removes local accounts, saved passwords, sessions and cache. Clear the search and uncheck all rows to reveal this action. |
| **Settings → General → Reset MegaBasterd2** | Removes all local accounts, saved passwords, sessions and cache, plus history, settings and proxies. The app closes. |

The two removal actions require an idle app and confirmation by typing `MegaBasterd2`. Both leave files on MEGA intact. **EMPTY ACCOUNT** permanently deletes remote content.

## Desktop, history and preferences

- The Windows installer preselects the Windows display language when available, even on upgrades. You can change it before installation. Change the app language separately in **Settings → General → Language**. The default follows the system. All 31 languages, including Simplified and Traditional Chinese and both Portuguese variants, can be selected without interrupting transfers. Existing messages keep their original language.
- Choose **Load translation** below the language selector to preview a trusted Qt `.qm` file. The **System default** label updates immediately and the selected language stays the same. To preview a revision, load the updated file again. Missing entries use the selected language. Enable **Keep a local copy for future sessions** to save or replace the translation for subsequent launches. Turn it off to use the translation only until you exit. **Reset** or switching languages removes the saved copy and ends the preview. The original file stays intact. See [translation previews, recovery and `--translation`](desktop-build.md#preview-a-translation).
- In **General**, choose light or dark appearance, adjust **Interface zoom** or toggle **Show confirmation when copying**. Use the standard zoom shortcuts to resize the interface. Press **Ctrl+0** to return to 100%.

### Startup, tray and updates

- The Windows portable launcher shows the app icon while extracting the runtime and dismisses it when the application draws its first frame.
- Reopen the current window on a second launch of the same version. A different running build shows an exit prompt. Enable **Settings → General → Show icon in system tray** on supported desktops. Minimize or close to the tray and exit from its menu. Quitting with jobs in progress or on hold shows the download and upload counts. Cancel to leave both queues untouched or confirm to stop work and close after the workers finish.
- When the app is hidden in the tray, receive a notification when a queue finishes. Nearby completions share one notification. If any transfer failed, the notification identifies the affected queue. Click the notification to reopen the window. **Exit when all transfers finish successfully** is off by default. It leaves the app open after failures or cancellations, during account checks and while links or dialogs are awaiting review.
- In **About**, click [official MEGA SDK](https://github.com/meganz/sdk) or [MEGA’s Terms of Service](https://mega.io/terms) in the notice at the bottom of the dialog.
- Open **About → Check for updates** to check manually. A yellow bell signals a new release. Choose **Install and restart** where supported or **Open release** for manual installation. Stop streaming and let pending work finish before restarting. See [updates](getting-started.md#updates).

### Preferences and diagnostics

- Multi-line editors show a vertical scrollbar whenever the text overflows. It stays visible when idle and disappears once the text fits.

- Under General, **Export settings** saves a password-encrypted `.mb2backup` file (up to 512 MiB). Choose the file name and location first. After clicking **Save**, enter and confirm the backup password, then click **Export settings**. The eye button shows both fields until you click it again or close the dialog. MegaBasterd2 finishes saving the profile, exports it and restarts. The backup includes preferences, MegaDoctor accounts, saved credentials and sessions, history, queues, pending work, automation, proxy lists, rankings, blocks and test results. Keep the password safe. It cannot be recovered.
- **Import settings** restores the profile on restart. Only restore trusted backups because saved automation can execute commands. Existing proxy profiles, addresses and subscriptions are kept when lists are merged. Local entries take precedence over duplicates. A discarded duplicate does not add a second password to the credential store. Other profile data is replaced, so make a backup of the current profile first. Sessions may expire. Uploaded originals, downloaded files and partial transfer data stay outside the backup. Keep them at the saved paths to resume transfers.
- Older settings ZIP and JSON files remain importable. They restore only the settings and list URLs those formats stored. Importing keeps existing list subscriptions and their cached proxies.
- Windows protects new desktop credentials and queued links with user-scoped DPAPI in the local profile. Large queues can retain their links without creating a Windows Credential Manager entry per file. Existing entries remain in Credential Manager. Profile backups also include older credentials referenced by this profile, even when they are absent from its local DPAPI index. Keep the profile with its original Windows user. Linux uses the system secret service. macOS builds use the Data Protection Keychain by default. The [login Keychain build](desktop-build.md#build-on-macos) uses a separate store and does not migrate saved credentials.
- Open **Settings → Debug log** to record, filter, copy or save up to 10,000 recent events. The live view follows new entries until you scroll up. Scroll back to the bottom to resume following. Recording starts off. A SmartProxy test turns it on until you switch it off. Only the preference survives a restart. Events omit account names, proxy addresses, credentials, file paths and URLs. Saved text files are readable by anyone with access to them.

## Preview limits

### Downloads

Every queued file download uses a recovery workspace on writable storage. Restoring the queue automatically also requires the protected source and local queue database.

A dedicated folder next to the destination or inside the selected temporary folder holds partially decrypted file contents and keyed chunk receipts. Use a trusted volume that supports access restrictions. Passwords must be entered again. Closing the application preserves resumable work regardless of the cancellation preference. If the source cannot be saved, re-add the exact same source with the same account, destination and temporary folder. The app locates the workspace from a digest of the original descriptor and destination. The source and password are absent from the workspace. A local write failure stops the download for retry. A failed transfer keeps its receipts for Retry.

The patched SDK restores authenticated chunks for public files, files selected in folders and authorized private files. A restart can repeat an incomplete chunk. The SDK still verifies the final file. SDK checkpoint tests use local encrypted data. Live service recovery remains to be verified.

### Uploads

Upload recovery depends on the system credential store and a writable profile. A failed start marker stops dispatch before the first remote write. A failed checkpoint stops the remaining folder work. Recovery checks local file sizes and modification times and matches remote handles, names, types, ownership, parents, sizes and direct child counts.

On Windows a read handle blocks writes and deletion while the SDK reads a whole file directly. This applies to folder contents too. A supported NTFS change record binds the checkpoint to the file identity and version. Older content-based checkpoints and filesystems without a supported change record use an in-place SHA-256 pass. Other platforms and virtual file ranges still use a private snapshot with a content digest.

The encrypted journal binds the SDK record to the job, account, destination, entry, size and source version. The app collects each distinct SDK update for confirmed upload bytes, coalesces pending writes on the worker and flushes pending progress when stopping. The SDK can restore confirmed blocks, including out-of-order ranges, and request missing data. If a valid checkpoint or server session is unavailable the current file can start again from byte zero. An explicit restart discards partial progress. The offline checks cover HTTP and WebSocket admission, gaps and final MACs. Live server retention after an interruption still needs validation.

New upload scans in the background and shows running totals. The preview has no fixed item quota. It indexes all entries for exact totals and prepares nested display rows when their folders open. Available memory and the 256-level depth guard still apply. Each unsplit folder uses one of the 10,000 queue positions. Planning skips duplicate input paths and rejects symlinks, Windows reparse points and remote root name conflicts. An older job without saved handles cannot adopt a pre-existing remote tree. An interruption between a remote write and its local checkpoint can require manual review. Files and folders already created on the server may remain after a failure or cancellation.

#### Local storage for large folders

MegaBasterd2 saves the file list, paths, sizes and timestamps in the local profile. A folder with many small files or long names can need more space for this list than a folder with a few large videos.

- Version 1.0.34 stores large lists for pending uploads, preparation drafts and retries in encrypted, authenticated 1 MiB blocks in SQLite. Small records keep their existing format. These blocks only contain recovery data. They do not split the files sent to MEGA.
- The previous 256 MiB quotas for the queue and retry data are gone. Each record and all its blocks commit together. If a write fails, check free space on the profile drive and retry. Leave room for SQLite transaction files. The app still needs enough memory to rebuild the selection.
- Existing records remain readable. Earlier releases cannot read the new block format. Complete pending uploads and retries before downgrading. The separate 512 MiB limit for exporting an entire profile still applies.

An individual error or cancellation holds remaining uploads on that account while the session and destination are valid. Resume the remaining jobs from Uploads. If a session expires, the affected jobs wait for the original account. Other accounts continue.

### Accounts and translations

Live updates require a signed-in session. SDK sign-in, storage reporting, remote edits and uploads still need validation on live accounts. Account registration is outside this build. The Mail.tm reader has only been exercised with synthetic responses.

The interface includes English and 30 translated catalogs. See the [localization guide](localization.md) for regional terminology, review procedures and compact-window checks. Native speakers can preview corrections before submitting them. System dialogs can use the operating system language.

### SmartProxy validation

Two eligible proxies are needed for two separate routes. Short direct MegaCrypter downloads have been verified against a live service with one and six slots. Full-file integrity checks and proxy routing have been tested locally. Independent exit IPs have not been verified.

## Automation

**Settings → Automation** offers a command and a webhook for each event. You can enable either or both independently.

| Event | When it runs |
| --- | --- |
| Download quota | A download reports a quota limit (509). The webhook is a notification and has its own two-minute cooldown. |
| Downloads | The download queue finishes with at least one successful item. |
| Uploads | The upload queue finishes with at least one successful item. |
| All transfers | Both queues are idle after a successful batch without failures or cancellations. |
| Account checks | An account review finishes. |
| File search | A file search finishes. |

Every action starts disabled. Events arriving while the credential store loads are grouped by action and checked against the saved settings once loading finishes. The debug log records the action type and outcome without its arguments or webhook URL. Select a program or enter its path and arguments, quote paths containing spaces, turn on the action and save it. **Test** uses the text on screen immediately, even before saving.

Commands run in the current user's session. The application adds no arguments, passes no downloaded text to a shell and reports process startup. For an anonymous direct MEGA quota wait, the app stops the command process after five minutes and prevents overlapping runs. After a successful exit (code 0), it waits 15 seconds and checks HTTPS connectivity to mega.nz over the download route. It makes at most three checks, 15 seconds apart, with a five-second timeout each. A 429 or 509 stops the checks. If MEGA is reachable, the queue retries to determine whether quota is available. If connectivity fails, the original deadline remains. Enable **Debug log** to see command outcomes, probe attempts, HTTP status, retries and saved waits without recording the command or IP address. If your script reconnects a VPN, wait for the new connection before exiting and return a nonzero code on failure. The app does not check your public IP. Use **Retry** in the Transfers quota banner after a manual reconnect or restart. Both actions preserve rate limits, paused jobs and proxy-only restrictions. A new quota response reinstates the wait. Each automatic command has its own two-minute cooldown. A download quota response (509) and a rate limit (429) are handled separately. Only the former runs the quota command. A queue must finish at least one successful item to run its completion command.

Each webhook sends one GET to the entered URL with no appended account or file data. Redirects are rejected. The request times out after 15 seconds. Use HTTPS for remote endpoints. Automatic exit waits for dispatch. The tray notification preference is independent. Command lines and webhook URLs are protected locally and included in encrypted profile backups.

## Common questions

<details>
<summary><strong>When does SmartProxy apply?</strong></summary>

[SmartProxy](#smartproxy) applies to eligible anonymous MEGA and MegaCrypter download and streaming data. Account transfers and uploads follow the [general proxy](#general-proxy) settings. Set the default for new downloads under **Settings → SmartProxy** or override it in the batch. Streaming has its own switch.

</details>

<details>
<summary><strong>What happens after an interruption?</strong></summary>

Supported downloads resume from verified blocks. For uploads, the app remembers completed files and parts. The SDK can reuse confirmed blocks if the source is unchanged and MEGA still accepts the upload session. Otherwise the file or part starts again. Keep the originals until you verify the result. See [recovery requirements](#preview-limits).

</details>

<details>
<summary><strong>Can I browse an account without signing in again?</strong></summary>

**Cached** means you are viewing saved data. **Checked** means the last account check succeeded. **Signed in** means a live SDK client is connected. MegaDoctor can reconnect an imported account and verify the selected file before a remote operation.

</details>

</div>
