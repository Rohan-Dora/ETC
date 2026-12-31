//! Indentation based parser: every line is a node, deeper lines are its children.

#[derive(Debug, Clone)]
pub struct Node {
    pub file: String,
    pub line: usize,
    pub words: Vec<String>,
    pub children: Vec<Node>,
}

impl Node {
    pub fn head(&self) -> String {
        self.words.first().map(|w| w.to_lowercase()).unwrap_or_default()
    }
    pub fn at(&self) -> String {
        format!("{}:{}", self.file, self.line)
    }
}

/// Removes /* */ comments but keeps newlines, so line numbers stay correct.
fn strip_comments(src: &str, file: &str) -> Result<String, String> {
    let mut out = String::new();
    let mut chars = src.chars().peekable();
    let mut quote: Option<char> = None;
    let mut comment = false;
    while let Some(c) = chars.next() {
        if comment {
            if c == '*' && chars.peek() == Some(&'/') {
                chars.next();
                comment = false;
            } else if c == '\n' {
                out.push('\n');
            }
        } else if let Some(q) = quote {
            out.push(c);
            if c == q || c == '\n' {
                quote = None;
            }
        } else if c == '/' && chars.peek() == Some(&'*') {
            chars.next();
            comment = true;
        } else {
            if c == '"' || c == '\'' {
                quote = Some(c);
            }
            out.push(c);
        }
    }
    if comment {
        return Err(format!("{file}: /* comment band nahi hua"));
    }
    Ok(out)
}

/// Strings keep their opening quote, so "home" and home stay different.
fn split_words(line: &str, at: &str) -> Result<Vec<String>, String> {
    let mut words = Vec::new();
    let mut chars = line.chars().peekable();
    while let Some(c) = chars.next() {
        if c.is_whitespace() {
            continue;
        }
        let mut word = c.to_string();
        if c == '"' || c == '\'' {
            let mut closed = false;
            for n in chars.by_ref() {
                if n == c {
                    closed = true;
                    break;
                }
                word.push(n);
            }
            if !closed {
                return Err(format!("{at}: text ka quote band nahi hua"));
            }
        } else if c.is_alphanumeric() || c == '_' || c == '#' {
            while let Some(&n) = chars.peek() {
                if n.is_alphanumeric() || n == '_' || n == '.' {
                    word.push(n);
                    chars.next();
                } else {
                    break;
                }
            }
        }
        words.push(word);
    }
    Ok(words)
}

pub fn parse(src: &str, file: &str) -> Result<Vec<Node>, String> {
    let clean = strip_comments(src, file)?;
    let mut stack: Vec<(usize, Node)> = Vec::new();
    let mut roots = Vec::new();
    let mut levels: Vec<usize> = vec![0];
    for (i, raw) in clean.lines().enumerate() {
        if raw.trim().is_empty() {
            continue;
        }
        let at = format!("{file}:{}", i + 1);
        let indent = raw.chars().take_while(|c| *c == ' ').count();
        if raw.chars().nth(indent) == Some('\t') {
            return Err(format!("{at}: tab nahi, space use karo"));
        }
        let current = *levels.last().unwrap_or(&0);
        if indent > current {
            if stack.is_empty() {
                return Err(format!("{at}: pehli line me indent nahi hona chahiye"));
            }
            levels.push(indent);
        } else {
            while *levels.last().unwrap_or(&0) > indent {
                levels.pop();
            }
            if *levels.last().unwrap_or(&0) != indent {
                return Err(format!("{at}: indent upar ki kisi line se match nahi karta"));
            }
        }
        close(&mut stack, &mut roots, indent);
        let words = split_words(raw, &at)?;
        let node = Node { file: file.to_string(), line: i + 1, words, children: Vec::new() };
        stack.push((indent, node));
    }
    close(&mut stack, &mut roots, 0);
    Ok(roots)
}

/// Moves finished nodes (same or deeper indent) into their parent.
fn close(stack: &mut Vec<(usize, Node)>, roots: &mut Vec<Node>, indent: usize) {
    while stack.last().map_or(false, |(d, _)| *d >= indent) {
        if let Some((_, node)) = stack.pop() {
            match stack.last_mut() {
                Some((_, parent)) => parent.children.push(node),
                None => roots.push(node),
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn nested_blocks_and_comments() {
        let tree = parse("screen Home /* a\nb */\n  column\n    text 'hi'\n", "t").unwrap();
        assert_eq!(tree.len(), 1);
        assert_eq!(tree[0].children[0].children[0].line, 4);
    }

    #[test]
    fn bad_indent_is_an_error() {
        assert!(parse("a\n    b\n  c\n", "t").is_err());
    }
}
