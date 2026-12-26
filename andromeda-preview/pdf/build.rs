//! Links libqpdf, which reads the parts of a file and writes whole ones (src/qpdf.rs, src/write.cpp).

fn main() {
    println!("cargo:rerun-if-changed=src/write.cpp");
    match pkg_config::Config::new().atleast_version("11.0").probe("libqpdf") {
        Ok(qpdf) => {
            cc::Build::new().cpp(true).std("c++20").includes(&qpdf.include_paths).file("src/write.cpp").compile("andromeda_pdf_write");
            println!("cargo:rustc-link-lib=qpdf");
        }
        Err(e) => {
            println!("cargo:warning={e}");
            std::process::exit(1);
        }
    }
}
