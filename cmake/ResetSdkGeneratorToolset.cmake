# The SDK assigns a Visual Studio toolset on Windows. The root already selected
# the compiler through the developer environment and Ninja cannot accept -T.
unset(CMAKE_GENERATOR_TOOLSET)
