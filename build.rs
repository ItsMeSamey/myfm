fn main() {
    let out = std::env::var("OUT_DIR").unwrap();
    assert!(
        std::process::Command::new("cc")
            .args(["-O2", "-c", "src/mtp.c", "-o", &format!("{out}/mtp.o")])
            .status()
            .unwrap()
            .success()
    );
    assert!(
        std::process::Command::new("ar")
            .args([
                "crs",
                &format!("{out}/libmyfm_mtp.a"),
                &format!("{out}/mtp.o")
            ])
            .status()
            .unwrap()
            .success()
    );
    println!("cargo:rustc-link-search=native={out}");
    println!("cargo:rustc-link-lib=static=myfm_mtp");
    println!("cargo:rustc-link-lib=mtp");
    println!("cargo:rerun-if-changed=src/mtp.c");
}
