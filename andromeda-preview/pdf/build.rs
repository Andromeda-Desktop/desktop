//! Links libqpdf, which reads the parts of a file and writes whole ones (src/qpdf.rs, src/write.cpp), and GnuTLS, which
//! checks the signatures of certificates (src/cms.rs, src/cms.cpp).

fn main() {
    for (library, least, source) in [("libqpdf", "11.0", "write"), ("gnutls", "3.7", "cms")] {
        let file = format!("src/{source}.cpp");
        println!("cargo:rerun-if-changed={file}");
        match pkg_config::Config::new().atleast_version(least).cargo_metadata(false).probe(library) {
            Ok(found) => {
                // The package builds ask for LTO in CXXFLAGS, which come after these flags: Rust's linker needs machine
                // code beside GCC's LTO data.
                cc::Build::new()
                    .cpp(true)
                    .std("c++20")
                    .includes(&found.include_paths)
                    .flag_if_supported("-ffat-lto-objects")
                    .file(&file)
                    .compile(&format!("andromeda_pdf_{source}"));
                for path in found.link_paths {
                    println!("cargo:rustc-link-search=native={}", path.display());
                }
                for name in found.libs {
                    println!("cargo:rustc-link-lib={name}");
                }
            }
            Err(e) => {
                println!("cargo:warning={e}");
                std::process::exit(1);
            }
        }
    }
}
