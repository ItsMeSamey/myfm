use std::{env, path::PathBuf, process::Command};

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
    optional_fuse();
}

fn optional_fuse() {
    println!("cargo:rustc-check-cfg=cfg(myfm_fuse3)");
    println!("cargo:rerun-if-changed=src/archive_vfs.c");
    let Ok(flags) = Command::new("pkg-config")
        .args(["--cflags", "fuse3"])
        .output()
    else {
        return;
    };
    if !flags.status.success() {
        return;
    }
    let out = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    let object = out.join("archive_vfs.o");
    let library = out.join("libmyfm_archive_vfs.a");
    let cc = env::var_os("CC").unwrap_or_else(|| "cc".into());
    let ar = env::var_os("AR").unwrap_or_else(|| "ar".into());
    let flags = String::from_utf8_lossy(&flags.stdout);
    let mut compiler = Command::new(cc);
    if env::var_os("CARGO_FEATURE_NATIVE_QA").is_some(){compiler.arg("-DMYFM_NATIVE_QA=1");}
    let built = compiler
        .args(flags.split_whitespace())
        .args(["-O2", "-fPIC", "-c", "src/archive_vfs.c", "-o"])
        .arg(&object)
        .status()
        .is_ok_and(|s| s.success());
    if !built {
        panic!("Optional FUSE shim compilation failed");
    }
    assert!(
        Command::new(ar)
            .arg("crs")
            .arg(&library)
            .arg(&object)
            .status()
            .is_ok_and(|s| s.success())
    );
    println!("cargo:rustc-cfg=myfm_fuse3");
    println!("cargo:rustc-link-search=native={}", out.display());
    println!("cargo:rustc-link-lib=static=myfm_archive_vfs");
    println!("cargo:rustc-link-lib=dl");
    println!("cargo:rustc-link-lib=pthread");
}
