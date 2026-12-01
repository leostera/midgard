# The download and pass-through tests run shell scripts as stand-in binaries.
exclude = if match?({:win32, _}, :os.type()), do: [:unix], else: []
ExUnit.start(exclude: exclude)
