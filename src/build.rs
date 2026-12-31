//! AndroidManifest.xml generation and APK packaging with the Android SDK/NDK.

use crate::project::Project;
use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

const HOST: &str = include_str!("../runtime/host.c");

fn xml(s: &str) -> String {
    s.replace('&', "&amp;").replace('<', "&lt;").replace('>', "&gt;").replace('"', "&quot;")
}

pub fn manifest(p: &Project) -> String {
    let permissions: String = p
        .permissions
        .iter()
        .map(|name| {
            let limit = if name.ends_with("READ_EXTERNAL_STORAGE") { " android:maxSdkVersion=\"32\"" } else { "" };
            format!("    <uses-permission android:name=\"{}\"{limit}/>\n", xml(name))
        })
        .collect();
    let icon = if p.icon.is_some() { " android:icon=\"@mipmap/ic_launcher\"" } else { "" };
    format!(
        r#"<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="{package}">
{permissions}    <application android:label="{label}"{icon} android:hasCode="false" android:extractNativeLibs="true">
        <activity android:name="android.app.NativeActivity" android:exported="true" android:configChanges="orientation|screenSize|keyboardHidden">
            <meta-data android:name="android.app.lib_name" android:value="app"/>
            <intent-filter>
                <action android:name="android.intent.action.MAIN"/>
                <category android:name="android.intent.category.LAUNCHER"/>
            </intent-filter>
        </activity>
    </application>
</manifest>
"#,
        package = p.package,
        label = xml(&p.name),
    )
}

fn run(cmd: &mut Command) -> Result<(), String> {
    let status = cmd.status().map_err(|e| format!("{cmd:?}: {e}"))?;
    if status.success() {
        Ok(())
    } else {
        Err(format!("command fail: {cmd:?}"))
    }
}

/// Highest version folder, compared as numbers.
fn newest(dir: &Path, prefix: &str) -> Result<PathBuf, String> {
    let key = |p: &PathBuf| -> Vec<u32> {
        p.file_name()
            .map(|n| n.to_string_lossy().into_owned())
            .unwrap_or_default()
            .trim_start_matches(prefix)
            .split('.')
            .map(|x| x.parse().unwrap_or(0))
            .collect()
    };
    fs::read_dir(dir)
        .map_err(|e| format!("{}: {e}", dir.display()))?
        .flatten()
        .map(|e| e.path())
        .max_by_key(key)
        .ok_or_else(|| format!("{} khali hai", dir.display()))
}

fn var(names: &[&str]) -> Result<PathBuf, String> {
    names
        .iter()
        .find_map(|n| env::var_os(n))
        .map(PathBuf::from)
        .ok_or_else(|| format!("{} set nahi hai (APK GitHub Actions me banao)", names[0]))
}

fn io<T>(r: std::io::Result<T>) -> Result<T, String> {
    r.map_err(|e| e.to_string())
}

pub fn apk(p: &Project, root: &Path) -> Result<PathBuf, String> {
    let sdk = var(&["ANDROID_HOME", "ANDROID_SDK_ROOT"])?;
    let ndk = var(&["ANDROID_NDK_LATEST_HOME", "ANDROID_NDK_HOME"])?;
    let tools = newest(&sdk.join("build-tools"), "")?;
    let jar = newest(&sdk.join("platforms"), "android-")?.join("android.jar");
    let clang = ndk.join("toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android28-clang");

    let out = root.join("build");
    if out.exists() {
        io(fs::remove_dir_all(&out))?;
    }
    let lib = out.join("apk/lib/arm64-v8a");
    io(fs::create_dir_all(&lib))?;
    io(fs::write(out.join("AndroidManifest.xml"), manifest(p)))?;
    io(fs::write(out.join("app.h"), &p.scene))?;
    io(fs::write(out.join("host.c"), HOST))?;
    run(Command::new(clang)
        .args(["-shared", "-fPIC", "-O2", "-Wall", "-Wl,-z,max-page-size=16384"])
        .arg(out.join("host.c"))
        .arg("-o")
        .arg(lib.join("libapp.so"))
        .args(["-landroid", "-llog", "-pthread"]))?;

    let unsigned = out.join("unsigned.apk");
    let mut link = Command::new(tools.join("aapt2"));
    link.arg("link").arg("-o").arg(&unsigned).arg("-I").arg(&jar);
    link.arg("--manifest").arg(out.join("AndroidManifest.xml"));
    link.args(["--min-sdk-version", "28", "--target-sdk-version", "35"]);
    link.args(["--version-code", &env::var("GITHUB_RUN_NUMBER").unwrap_or_else(|_| "1".into())]);
    link.args(["--version-name", &p.version]);
    if let Some(assets) = &p.assets {
        link.arg("-A").arg(assets);
    }
    if let Some(icon) = &p.icon {
        let dir = out.join("res/mipmap-xxxhdpi");
        io(fs::create_dir_all(&dir))?;
        io(fs::copy(icon, dir.join("ic_launcher.png")))?;
        let compiled = out.join("res.zip");
        run(Command::new(tools.join("aapt2"))
            .arg("compile")
            .arg("--dir")
            .arg(out.join("res"))
            .arg("-o")
            .arg(&compiled))?;
        link.arg(&compiled);
    }
    run(&mut link)?;
    run(Command::new("zip").current_dir(out.join("apk")).args(["-q", "-r", "../unsigned.apk", "lib"]))?;
    let aligned = out.join("aligned.apk");
    run(Command::new(tools.join("zipalign")).args(["-f", "-p", "4"]).arg(&unsigned).arg(&aligned))?;

    let (key, pass) = match env::var_os("ETC_KEYSTORE") {
        Some(k) => (PathBuf::from(k), env::var("ETC_KEYSTORE_PASSWORD").map_err(|_| "ETC_KEYSTORE_PASSWORD set karo")?),
        None => {
            println!("warning: ek baar wali signing key; update se pehle purani app uninstall karni hogi");
            let key = out.join("temp.jks");
            run(Command::new("keytool")
                .args(["-genkeypair", "-alias", "etc", "-keyalg", "RSA", "-keysize", "2048"])
                .args(["-validity", "10000", "-storepass", "throwaway", "-dname", "CN=etc", "-keystore"])
                .arg(&key))?;
            (key, "throwaway".to_string())
        }
    };
    let apk = out.join("app.apk");
    run(Command::new(tools.join("apksigner"))
        .env("ETC_PASS", pass)
        .args(["sign", "--ks-pass", "env:ETC_PASS", "--ks"])
        .arg(key)
        .arg("--out")
        .arg(&apk)
        .arg(&aligned))?;
    Ok(apk)
}
