//! Loads main.etc + config.etc, follows `load`, and checks names and assets.

use crate::parse::{parse, Node};
use crate::scene::header;
use std::collections::{HashMap, HashSet};
use std::fs;
use std::path::{Path, PathBuf};

pub struct Project {
    pub name: String,
    pub package: String,
    pub version: String,
    pub icon: Option<PathBuf>,
    pub permissions: Vec<String>,
    pub assets: Option<PathBuf>,
    /// Generated C tables for the runtime.
    pub scene: String,
    pub screens: usize,
}

/// Finds a child ignoring capital/small letters (Assets and assets are the same).
pub fn find(dir: &Path, path: &str) -> Option<PathBuf> {
    let mut current = dir.to_path_buf();
    for part in path.split('/').filter(|p| !p.is_empty()) {
        let wanted = part.to_lowercase();
        current = fs::read_dir(&current)
            .ok()?
            .flatten()
            .find(|e| e.file_name().to_string_lossy().to_lowercase() == wanted)?
            .path();
    }
    Some(current)
}

pub fn text(word: &str) -> String {
    word.trim_start_matches(|c| c == '"' || c == '\'').to_string()
}

pub fn name_of(words: &[String]) -> String {
    words
        .iter()
        .take_while(|w| !matches!(w.as_str(), "(" | "=" | "with"))
        .map(|w| w.to_lowercase())
        .collect::<Vec<_>>()
        .join(" ")
}

fn read(path: &Path, root: &Path, seen: &mut HashSet<PathBuf>, out: &mut Vec<Node>) -> Result<(), String> {
    let real = fs::canonicalize(path).map_err(|e| format!("{}: {e}", path.display()))?;
    if !seen.insert(real) {
        return Ok(());
    }
    let src = fs::read_to_string(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let label = path.strip_prefix(root).unwrap_or(path).display().to_string();
    for node in parse(&src, &label)? {
        if node.head() != "load" {
            out.push(node);
            continue;
        }
        let folder = node.words.get(1).map_or(false, |w| w.eq_ignore_ascii_case("folder"));
        let target = node
            .words
            .get(if folder { 2 } else { 1 })
            .map(|w| text(w))
            .ok_or_else(|| format!("{}: load ke baad file ka naam likho", node.at()))?;
        let found = find(root, &target).ok_or_else(|| format!("{}: '{target}' nahi mila", node.at()))?;
        if folder {
            let mut files: Vec<PathBuf> = fs::read_dir(&found)
                .map_err(|e| format!("{}: {e}", node.at()))?
                .flatten()
                .map(|e| e.path())
                .filter(|p| p.extension().map_or(false, |x| x.eq_ignore_ascii_case("etc")))
                .collect();
            files.sort();
            for file in files {
                read(&file, root, seen, out)?;
            }
        } else {
            read(&found, root, seen, out)?;
        }
    }
    Ok(())
}

fn permission(name: &str, at: &str) -> Result<Vec<String>, String> {
    let list: &[&str] = match name.to_lowercase().as_str() {
        "photos" => &["READ_MEDIA_IMAGES", "READ_EXTERNAL_STORAGE"],
        "storage" => &["READ_MEDIA_IMAGES", "READ_MEDIA_VIDEO", "READ_EXTERNAL_STORAGE"],
        "videos" => &["READ_MEDIA_VIDEO", "READ_EXTERNAL_STORAGE"],
        "music" => &["READ_MEDIA_AUDIO", "READ_EXTERNAL_STORAGE"],
        "camera" => &["CAMERA"],
        "mic" => &["RECORD_AUDIO"],
        "location" => &["ACCESS_FINE_LOCATION", "ACCESS_COARSE_LOCATION"],
        "internet" => &["INTERNET"],
        "vibrate" => &["VIBRATE"],
        "notifications" => &["POST_NOTIFICATIONS"],
        _ if name.contains('.') => return Ok(vec![name.to_string()]),
        _ => return Err(format!("{at}: permission '{name}' pata nahi")),
    };
    Ok(list.iter().map(|p| format!("android.permission.{p}")).collect())
}

fn check(node: &Node, screens: &HashMap<String, &Node>, assets: Option<&PathBuf>) -> Result<(), String> {
    let head = node.head();
    let second = node.words.get(1).map(|w| w.to_lowercase()).unwrap_or_default();
    if (head == "go" && second == "to") || (head == "replace" && second == "with") {
        let target = name_of(&node.words[2..]);
        if !screens.contains_key(&target) {
            return Err(format!("{}: screen '{target}' nahi hai", node.at()));
        }
    }
    if head == "image" {
        if let Some(word) = node.words.get(1).filter(|w| w.starts_with('"') || w.starts_with('\'')) {
            let file = text(word);
            if assets.and_then(|a| find(a, &file)).is_none() {
                return Err(format!("{}: assets me '{file}' nahi hai", node.at()));
            }
        }
    }
    for child in &node.children {
        check(child, screens, assets)?;
    }
    Ok(())
}

pub fn load(root: &Path) -> Result<Project, String> {
    let mut seen = HashSet::new();
    let mut nodes = Vec::new();
    for entry in ["config.etc", "main.etc"] {
        if let Some(path) = find(root, entry) {
            read(&path, root, &mut seen, &mut nodes)?;
        }
    }
    let app = nodes
        .iter()
        .find(|n| n.head() == "app")
        .ok_or("config.etc me `app \"Naam\"` likho")?;
    let name = app
        .words
        .get(1)
        .map(|w| text(w))
        .ok_or_else(|| format!("{}: app ka naam likho", app.at()))?;

    let assets = find(root, "assets");
    let (mut package, mut version, mut start) = (String::new(), "1.0".to_string(), String::new());
    let mut icon = None;
    let mut permissions: Vec<String> = Vec::new();
    for item in &app.children {
        let value = item.words.get(1).map(|w| text(w)).unwrap_or_default();
        match item.head().as_str() {
            "package" => package = value,
            "version" => version = value,
            "start" => start = name_of(&item.words[1..]),
            "icon" => {
                let found = assets.as_ref().and_then(|a| find(a, &value));
                if found.is_none() || !value.to_lowercase().ends_with(".png") {
                    return Err(format!("{}: icon assets ke andar ki .png file honi chahiye", item.at()));
                }
                icon = found;
            }
            "permission" => {
                for word in item.words.iter().skip(1).filter(|w| w.as_str() != ",") {
                    for p in permission(&text(word), &item.at())? {
                        if !permissions.contains(&p) {
                            permissions.push(p);
                        }
                    }
                }
            }
            other => return Err(format!("{}: app ke andar '{other}' pata nahi", item.at())),
        }
    }
    let valid = package.split('.').count() > 1
        && package.split('.').all(|p| {
            p.starts_with(|c: char| c.is_ascii_alphabetic())
                && p.chars().all(|c| c.is_ascii_alphanumeric() || c == '_')
        });
    if !valid {
        return Err("config.etc me sahi package likho, jaise: package com.ryzix.gallery".to_string());
    }

    let mut screens: HashMap<String, &Node> = HashMap::new();
    for node in &nodes {
        match node.head().as_str() {
            "screen" => {
                if screens.insert(name_of(&node.words[1..]), node).is_some() {
                    return Err(format!("{}: ye screen do baar likhi hai", node.at()));
                }
            }
            "font" | "icon" | "image" | "data" | "file" => {
                let file = node
                    .words
                    .iter()
                    .position(|w| w == "=")
                    .and_then(|i| node.words.get(i + 1))
                    .map(|w| text(w))
                    .ok_or_else(|| format!("{}: aise likho: font title = \"fonts/ab.otf\"", node.at()))?;
                if assets.as_ref().and_then(|a| find(a, &file)).is_none() {
                    return Err(format!("{}: assets me '{file}' nahi hai", node.at()));
                }
            }
            _ => {}
        }
    }
    for node in nodes.iter().filter(|n| matches!(n.head().as_str(), "screen" | "task")) {
        check(node, &screens, assets.as_ref())?;
    }
    let scene = header(&nodes, &start, assets.as_deref())?;
    let count = screens.len();
    Ok(Project { name, package, version, icon, permissions, assets, scene, screens: count })
}
