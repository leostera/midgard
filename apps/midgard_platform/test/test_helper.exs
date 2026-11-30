# Windows makes symlinks only with Developer Mode or administrator rights.
link =
  Path.join(Path.expand(System.tmp_dir!()), "symlink-probe-#{System.unique_integer([:positive])}")

symlinks = File.ln_s(link <> "-target", link) == :ok
File.rm(link)
native = System.get_env("LIBBEAM_PORT_NATIVE") == "1"

ExUnit.start(
  exclude:
    if(native, do: [], else: [native: true]) ++ if(symlinks, do: [], else: [symlinks: true])
)
