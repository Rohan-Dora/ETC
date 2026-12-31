//! Turns the start screen (and the screens it moves to) into C tables for the runtime.

use crate::parse::Node;
use crate::project::{find, name_of, text};
use std::collections::HashMap;
use std::path::Path;

const TEXT: u8 = 0;
const IMAGE: u8 = 1;
const BUTTON: u8 = 2;
const INPUT: u8 = 3;
const GRID: u8 = 4;

/// Entry animation read from `when screen opens` / `when appears`.
#[derive(Clone, Copy)]
struct Anim {
    scale: f32,
    alpha: f32,
    slide: u8,
    ms: u32,
    delay: u32,
    bounce: u8,
}

fn animation(node: &Node) -> Anim {
    let mut a = Anim { scale: 1.0, alpha: 1.0, slide: 0, ms: 0, delay: 0, bounce: 0 };
    let blocks = node.children.iter().filter(|c| {
        c.head() == "when" && c.words.iter().any(|w| w == "opens" || w == "appears")
    });
    for line in blocks.flat_map(|b| &b.children) {
        let w = &line.words;
        let after = |key: &str| w.iter().position(|v| v == key).and_then(|i| w.get(i + 1));
        let time = |key: &str| after(key).and_then(|v| v.trim_end_matches("ms").parse::<u32>().ok());
        match line.head().as_str() {
            "start" => {
                a.scale = after("scale").and_then(|v| v.parse::<f32>().ok()).unwrap_or(1.0);
                a.alpha = after("opacity").and_then(|v| v.parse::<f32>().ok()).unwrap_or(1.0);
            }
            "slide" => {
                a.slide = 1;
                a.alpha = 0.0;
            }
            "fade" => a.alpha = 0.0,
            "animate" => {}
            _ => continue,
        }
        a.ms = time("in").unwrap_or(a.ms);
        a.delay = time("after").unwrap_or(a.delay);
        a.bounce |= w.iter().any(|v| v == "bounce") as u8;
    }
    a
}

fn goes(node: &Node) -> bool {
    (node.head() == "go" && node.words.get(1).map_or(false, |w| w == "to")) || node.children.iter().any(goes)
}

fn opens_on_tap(node: &Node) -> bool {
    node.children.iter().any(|c| {
        (c.head() == "when" && c.words.iter().any(|w| w == "tap") && goes(c)) || opens_on_tap(c)
    })
}

/// Reads rules like `if filter is "Camera" and photo album is not "Camera"`.
fn filters(nodes: &[Node], out: &mut String) -> Result<(), String> {
    for node in nodes {
        let w = &node.words;
        if node.head() == "if" && w.len() > 4 && w[2] == "is" && w[4] == "and" {
            let quoted = |v: &String| v.starts_with('"') || v.starts_with('\'');
            if quoted(&w[3]) {
                let liked = w.iter().any(|v| v == "liked");
                let album = w.iter().skip(5).find(|v| quoted(v)).map(|v| text(v)).unwrap_or_default();
                if liked || w.iter().any(|v| v == "album") {
                    out.push_str(&format!("  {{{}, {}, {}}},\n", quote(&text(&w[3]))?, quote(&album)?, liked as u8));
                }
            }
        }
        filters(&node.children, out)?;
    }
    Ok(())
}

#[derive(Clone, Default)]
struct Style {
    size: u32,
    bold: bool,
    color: Vec<u32>,
    back: Vec<u32>,
    round: u32,
    pad_x: u32,
    pad_y: u32,
    width: u32,
    height: u32,
    top: u32,
    gap: u32,
    center: bool,
    grow: bool,
    hint: String,
}

struct Item {
    kind: u8,
    row: u32,
    label: String,
    style: Style,
    active: Style,
    group: u32,
    selected: bool,
    fill: bool,
    cond: u8,
    anim: Anim,
}

struct Ctx<'a> {
    lets: HashMap<String, Vec<String>>,
    styles: HashMap<String, &'a Node>,
    assets: Option<&'a Path>,
    items: Vec<Item>,
    rows: u32,
    groups: u32,
    cond: u8,
}

/// #RRGGBB or #RRGGBBAA to Android's 0xAARRGGBB.
fn hex(word: &str) -> Option<u32> {
    let h = word.strip_prefix('#')?;
    let v = u32::from_str_radix(h, 16).ok()?;
    match h.len() {
        6 => Some(0xff00_0000 | v),
        8 => Some(v.rotate_right(8)),
        _ => None,
    }
}

impl<'a> Ctx<'a> {
    fn colors(&self, words: &[String]) -> Vec<u32> {
        let mut out = Vec::new();
        for w in words {
            if let Some(c) = hex(w) {
                out.push(c);
            } else if let Some(value) = self.lets.get(&w.to_lowercase()) {
                out.extend(value.iter().filter_map(|v| hex(v)));
            }
        }
        out.truncate(3);
        out
    }

    /// Applies one property line. Unknown lines are ignored in this version.
    fn prop(&self, node: &Node, s: &mut Style, depth: u8) {
        let w = &node.words;
        let num = |i: usize| w.get(i).and_then(|v| v.parse::<u32>().ok());
        let after = |key: &str| w.iter().position(|v| v.eq_ignore_ascii_case(key)).and_then(|i| num(i + 1));
        match node.head().as_str() {
            "size" => s.size = num(1).unwrap_or(s.size),
            "bold" => s.bold = true,
            "color" => s.color = self.colors(&w[1..]),
            "background" => s.back = self.colors(&w[1..]),
            "round" => s.round = num(1).unwrap_or(999),
            "columns" => s.width = num(1).unwrap_or(3),
            "width" => s.width = num(1).unwrap_or(0),
            "height" => s.height = num(1).unwrap_or(0),
            "gap" => s.gap = num(1).unwrap_or(0),
            "center" => s.center = true,
            "grow" => s.grow = true,
            "margin" => s.top = after("top").or_else(|| num(1)).unwrap_or(0),
            "hint" => s.hint = w.get(1).map(|v| text(v)).unwrap_or_default(),
            "padding" => {
                if let Some(y) = num(1) {
                    s.pad_y = y;
                    s.pad_x = num(2).unwrap_or(y);
                } else {
                    s.pad_x = after("left").unwrap_or(s.pad_x);
                }
            }
            "use" if depth < 16 => {
                if let Some(style) = self.styles.get(&name_of(&w[1..])) {
                    for child in &style.children {
                        self.prop(child, s, depth + 1);
                    }
                }
            }
            _ => {}
        }
    }

    fn style_of(&self, node: &Node) -> Style {
        let mut s = Style::default();
        for child in &node.children {
            self.prop(child, &mut s, 0);
        }
        s
    }

    /// `{photos count}` becomes 0 while the list is empty.
    fn fill_text(&self, raw: &str) -> String {
        let mut out = raw.to_string();
        for (name, value) in &self.lets {
            if value.len() == 2 && value[0] == "[" {
                out = out.replace(&format!("{{{name} count}}"), "\u{1}");
            }
        }
        out
    }

    fn push(&mut self, kind: u8, row: u32, label: String, style: Style, fill: bool) {
        let active = style.clone();
        self.items.push(Item { kind, row, label, style, active, group: 0, selected: false, fill, cond: self.cond, anim: Anim { scale: 1.0, alpha: 1.0, slide: 0, ms: 0, delay: 0, bounce: 0 } });
    }

    fn widgets(&mut self, node: &'a Node, row: u32, fill: bool) -> Result<(), String> {
        let mut after_empty = false;
        for child in &node.children {
            let before = self.items.len();
            let was_empty = after_empty;
            after_empty = false;
            let second = child.words.get(1).cloned().unwrap_or_default();
            match child.head().as_str() {
                "text" => {
                    let style = self.style_of(child);
                    let label = self.fill_text(&text(&second));
                    self.push(TEXT, row, label, style, fill);
                }
                "button" => {
                    let style = self.style_of(child);
                    self.push(BUTTON, row, text(&second), style, fill);
                }
                "input" => {
                    let style = self.style_of(child);
                    let label = style.hint.clone();
                    self.push(INPUT, row, label, style, fill);
                }
                "image" if second.starts_with('"') || second.starts_with('\'') => {
                    let dir = self.assets.ok_or("assets folder nahi mila")?;
                    let file = find(dir, &text(&second)).ok_or_else(|| format!("{}: image nahi mili", child.at()))?;
                    let path = file.strip_prefix(dir).map_err(|e| e.to_string())?;
                    let style = self.style_of(child);
                    self.push(IMAGE, row, path.display().to_string(), style, fill);
                }
                "column" => {
                    let s = self.style_of(child);
                    self.widgets(child, row, fill || (s.grow && s.center))?;
                }
                "row" => {
                    self.rows += 1;
                    let id = self.rows;
                    self.widgets(child, id, fill)?;
                }
                "for" => self.repeat(child, row, fill),
                "if" if child.words.last().map_or(false, |w| w.eq_ignore_ascii_case("empty")) => {
                    let old = self.cond;
                    self.cond = 1;
                    self.widgets(child, row, fill)?;
                    self.cond = old;
                    after_empty = true;
                }
                "else" if was_empty => self.widgets(child, row, fill)?,
                "grid" => {
                    let mut style = self.style_of(child);
                    for image in child.children.iter().filter(|c| c.head() == "image") {
                        for line in &image.children {
                            if line.head() == "round" {
                                self.prop(line, &mut style, 0);
                            }
                        }
                    }
                    style.height = style.gap;
                    self.push(GRID, 0, String::new(), style, false);
                    // `when tap` + `go to ...` on a grid opens the photo full screen.
                    if let Some(last) = self.items.last_mut() {
                        last.selected = opens_on_tap(child);
                    }
                }
                _ => {}
            }
            // A plain widget adds exactly one item: give it this node's animation.
            if matches!(child.head().as_str(), "text" | "image" | "button") && self.items.len() == before + 1 {
                self.items[before].anim = animation(child);
            }
        }
        Ok(())
    }

    /// `for each name in ["A", "B"]` with a button inside: one button per name.
    fn repeat(&mut self, node: &Node, row: u32, fill: bool) {
        let var = node.words.get(2).map(|w| w.to_lowercase()).unwrap_or_default();
        let values: Vec<String> = node
            .words
            .iter()
            .filter(|w| w.starts_with('"') || w.starts_with('\''))
            .map(|w| text(w))
            .collect();
        for button in node.children.iter().filter(|c| c.head() == "button") {
            self.groups += 1;
            let mut normal = Style::default();
            let mut active = Style::default();
            let mut state = String::new();
            for line in &button.children {
                let is_choice = line.head() == "if"
                    && line.words.last().map_or(false, |w| w.to_lowercase() == var);
                if is_choice {
                    state = line.words.get(1).map(|w| w.to_lowercase()).unwrap_or_default();
                    for p in &line.children {
                        self.prop(p, &mut active, 0);
                    }
                } else if line.head() == "else" {
                    for p in &line.children {
                        self.prop(p, &mut normal, 0);
                    }
                } else {
                    self.prop(line, &mut normal, 0);
                    self.prop(line, &mut active, 0);
                }
            }
            let initial = self.lets.get(&state).and_then(|v| v.first()).map(|v| text(v));
            if state.is_empty() {
                active = normal.clone();
            }
            for value in &values {
                self.items.push(Item {
                    kind: BUTTON,
                    row,
                    label: value.clone(),
                    style: normal.clone(),
                    active: active.clone(),
                    group: self.groups,
                    selected: initial.as_ref() == Some(value),
                    fill,
                    cond: self.cond,
                    anim: animation(button),
                });
            }
        }
    }
}

/// C string with everything unusual written as octal bytes.
fn quote(s: &str) -> Result<String, String> {
    if s.chars().any(|c| c as u32 > 0xffff) {
        return Err(format!("'{s}': emoji abhi support nahi hai"));
    }
    let body: String = s
        .bytes()
        .map(|b| match b {
            b' '..=b'~' if b != b'"' && b != b'\\' && b != b'?' => (b as char).to_string(),
            _ => format!("\\{b:03o}"),
        })
        .collect();
    Ok(format!("\"{body}\""))
}

fn look(s: &Style) -> String {
    let c = |v: &[u32], i: usize| v.get(i).or_else(|| v.last()).copied().unwrap_or(0);
    format!(
        "{{{}, {}, {{0x{:08x}u, 0x{:08x}u, 0x{:08x}u}}, {{0x{:08x}u, 0x{:08x}u, 0x{:08x}u}}, {}}}",
        s.size,
        s.bold as u8,
        c(&s.color, 0),
        c(&s.color, 1),
        c(&s.color, 2),
        c(&s.back, 0),
        c(&s.back, 1),
        c(&s.back, 2),
        s.round
    )
}

/// Finds `wait 1500ms` followed by `replace with x` or `go to x`.
fn timer(screen: &Node) -> Option<(u32, String)> {
    for block in screen.children.iter().filter(|c| c.head() == "when") {
        let mut wait = None;
        for line in &block.children {
            let second = line.words.get(1).map(|w| w.to_lowercase()).unwrap_or_default();
            if line.head() == "wait" {
                wait = second.trim_end_matches("ms").parse::<u32>().ok();
            } else if (line.head() == "replace" && second == "with") || (line.head() == "go" && second == "to") {
                if let Some(ms) = wait {
                    return Some((ms, name_of(&line.words[2..])));
                }
            }
        }
    }
    None
}

pub fn header(nodes: &[Node], start: &str, assets: Option<&Path>) -> Result<String, String> {
    let mut screens = HashMap::new();
    let mut ctx = Ctx { lets: HashMap::new(), styles: HashMap::new(), assets, items: Vec::new(), rows: 0, groups: 0, cond: 0 };
    for node in nodes {
        match node.head().as_str() {
            "screen" => {
                screens.insert(name_of(&node.words[1..]), node);
            }
            "style" => {
                ctx.styles.insert(name_of(&node.words[1..]), node);
            }
            "let" => {
                if let Some(eq) = node.words.iter().position(|w| w == "=") {
                    ctx.lets.insert(name_of(&node.words[1..eq]), node.words[eq + 1..].to_vec());
                }
            }
            _ => {}
        }
    }

    let mut order = vec![start.to_string()];
    let mut table = String::new();
    let mut out = String::from("// generated by etc\n");
    let mut i = 0;
    while i < order.len() {
        let screen = *screens.get(&order[i]).ok_or_else(|| format!("screen '{}' nahi mili", order[i]))?;
        // The outer column carries the page style.
        let mut page = Style::default();
        for column in screen.children.iter().filter(|c| c.head() == "column") {
            for line in &column.children {
                ctx.prop(line, &mut page, 0);
            }
        }
        let (mut ms, mut next) = (0, -1);
        if let Some((wait, target)) = timer(screen) {
            let index = match order.iter().position(|n| *n == target) {
                Some(found) => found,
                None => {
                    order.push(target);
                    order.len() - 1
                }
            };
            ms = wait;
            next = index as i32;
        }
        ctx.items.clear();
        ctx.widgets(screen, 0, false)?;
        out.push_str(&format!("static Item items_{i}[] = {{\n"));
        for it in &ctx.items {
            let s = &it.style;
            out.push_str(&format!(
                "  {{{}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {:?}f, {:?}f, {}, {}, {}, {}}},\n",
                it.kind,
                it.row,
                quote(&it.label)?,
                look(s),
                look(&it.active),
                s.width,
                s.height,
                s.pad_x | (s.pad_y << 16),
                s.top,
                it.group,
                it.selected as u8,
                it.fill as u8,
                it.cond,
                it.anim.scale,
                it.anim.alpha,
                it.anim.slide,
                it.anim.ms,
                it.anim.delay,
                it.anim.bounce
            ));
        }
        // C does not allow an empty array.
        out.push_str("  {0, 0, \"\", {0}, {0}, 0, 0, 0, 0, 0, 0, 0}\n};\n");
        let back = page.back.first().copied().unwrap_or(0xff00_0000);
        table.push_str(&format!(
            "  {{items_{i}, {}, 0x{back:08x}u, {}, {}, {}, {ms}, {next}}},\n",
            ctx.items.len(),
            page.pad_x,
            page.gap,
            page.center as u8
        ));
        i += 1;
    }
    out.push_str("static const Filter filters[] = {\n");
    filters(nodes, &mut out)?;
    out.push_str("  {0, 0, 0}\n};\n");
    out.push_str(&format!("static const Screen screens[] = {{\n{table}}};\n"));
    Ok(out)
}
