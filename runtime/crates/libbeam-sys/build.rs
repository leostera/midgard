//! Links libbeam from a `//libbeam:dist` directory (libbeam RFD0004): its
//! `lib/link.txt` lists the archives and system libraries, one per line, in
//! Cargo's `rustc-link-lib` syntax.
use std::env;
use std::fs;
use std::path::PathBuf;

fn main() {
    println!("cargo:rerun-if-env-changed=LIBBEAM_DIST");
    let Some(dist) = env::var_os("LIBBEAM_DIST").map(PathBuf::from) else {
        panic!(
            "LIBBEAM_DIST is not set. Build libbeam with runtime/scripts/libbeam.sh, \
             or point LIBBEAM_DIST at a //libbeam:dist directory."
        );
    };
    let lib = dist.join("lib");
    let link = lib.join("link.txt");
    let lines = fs::read_to_string(&link).unwrap_or_else(|error| {
        panic!(
            "cannot read {}: {error}. Is LIBBEAM_DIST a //libbeam:dist directory? \
             runtime/scripts/libbeam.sh builds one.",
            link.display()
        )
    });
    println!("cargo:rerun-if-changed={}", link.display());
    println!("cargo:rustc-link-search=native={}", lib.display());
    for line in lines.lines().map(str::trim).filter(|line| !line.is_empty()) {
        if let Some(name) = line.strip_prefix("static=") {
            for archive in [format!("lib{name}.a"), format!("{name}.lib")] {
                let path = lib.join(archive);
                if path.exists() {
                    println!("cargo:rerun-if-changed={}", path.display());
                }
            }
        }
        println!("cargo:rustc-link-lib={line}");
    }
    println!("cargo:include={}", dist.join("include").display());
}
