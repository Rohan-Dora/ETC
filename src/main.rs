mod build;
mod parse;
mod project;
mod scene;

use std::path::PathBuf;

fn start() -> Result<(), String> {
    let mut args = std::env::args().skip(1);
    let command = args.next().unwrap_or_default();
    let root = PathBuf::from(args.next().unwrap_or_else(|| ".".into()));
    if !matches!(command.as_str(), "check" | "manifest" | "build") {
        return Err("use: etc check|manifest|build <project-folder>".into());
    }
    let p = project::load(&root)?;
    match command.as_str() {
        "check" => println!("OK: {} ({} screens)", p.name, p.screens),
        "manifest" => print!("{}", build::manifest(&p)),
        _ => println!("APK: {}", build::apk(&p, &root)?.display()),
    }
    Ok(())
}

fn main() {
    if let Err(e) = start() {
        eprintln!("error: {e}");
        std::process::exit(1);
    }
}
