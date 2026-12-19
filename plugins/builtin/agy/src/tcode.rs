//! A small client for t-code's plugin socket (tapi_1_3), Rust's standard library only, and the bits
//! of JSON the plugin needs. See t-code's docs/plugins.md for the protocol.

use std::io::{self, BufRead, BufReader, Write};

pub struct Tcode {
    reader: BufReader<Box<dyn io::Read + Send>>,
    writer: Box<dyn io::Write + Send>,
}

/// The connection's two ends: on Windows, where t-code also listens on TCP ($TCODE_TCP), there, the
/// key ($TCODE_TCP_KEY) sent first; else the Unix socket.
type Ends = (Box<dyn io::Read + Send>, Box<dyn io::Write + Send>);

fn open(socket: &str) -> io::Result<Ends> {
    if let Ok(tcp) = std::env::var("TCODE_TCP") {
        let mut stream = std::net::TcpStream::connect(tcp.as_str())?;
        let key = std::env::var("TCODE_TCP_KEY").unwrap_or_default();
        stream.write_all(format!("key {key}\0").as_bytes())?;
        return Ok((Box::new(stream.try_clone()?), Box::new(stream)));
    }
    #[cfg(unix)]
    {
        let stream = std::os::unix::net::UnixStream::connect(socket)?;
        Ok((Box::new(stream.try_clone()?), Box::new(stream)))
    }
    #[cfg(not(unix))]
    Err(io::Error::new(io::ErrorKind::Unsupported, format!("no $TCODE_TCP, and no Unix sockets here for {socket}")))
}

impl Tcode {
    /// A tapi_1_3 connection (views), said hello to with the plugin's token.
    pub fn connect(socket: &str, token: &str) -> io::Result<Tcode> {
        let (reader, writer) = open(socket)?;
        let mut t = Tcode { reader: BufReader::new(reader), writer };
        t.request(format!("hello tapi_1_3 {token}").trim_end())?;
        Ok(t)
    }

    /// One request, ended by a NUL (an argument may hold line breaks); the value after "ok".
    pub fn request(&mut self, request: &str) -> io::Result<String> {
        self.writer.write_all(request.as_bytes())?;
        self.writer.write_all(b"\0")?;
        let line = self.line()?.ok_or_else(|| io::Error::new(io::ErrorKind::UnexpectedEof, "t-code went away"))?;
        if line == "ok" {
            return Ok(String::new());
        }
        match line.strip_prefix("ok ") {
            Some(value) => Ok(value.to_string()),
            None => Err(io::Error::other(line)),
        }
    }

    /// The text after get-text's or get-selection's "ok", up to its NUL byte.
    pub fn until_nul(&mut self) -> io::Result<String> {
        let mut text = Vec::new();
        if self.reader.read_until(0, &mut text)? == 0 || text.pop() != Some(0) {
            return Err(io::Error::new(io::ErrorKind::UnexpectedEof, "t-code went away"));
        }
        String::from_utf8(text).map_err(io::Error::other)
    }

    /// The next line without its line break; None when t-code went away.
    pub fn line(&mut self) -> io::Result<Option<String>> {
        let mut line = String::new();
        if self.reader.read_line(&mut line)? == 0 {
            return Ok(None);
        }
        Ok(Some(line.trim_end_matches('\n').to_string()))
    }
}

/// A JSON string.
pub fn quote(text: &str) -> String {
    let mut out = String::with_capacity(text.len() + 2);
    out.push('"');
    for c in text.chars() {
        match c {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\t' => out.push_str("\\t"),
            c if (c as u32) < 0x20 => out.push_str(&format!("\\u{:04x}", c as u32)),
            c => out.push(c),
        }
    }
    out.push('"');
    out
}

/// The JSON string starting at text[*at] (its quote), unescaped; *at ends past its closing quote.
fn string_at(text: &str, at: &mut usize) -> Option<String> {
    let bytes = text.as_bytes();
    if bytes.get(*at) != Some(&b'"') {
        return None;
    }
    let mut out = String::new();
    let mut chars = text[*at + 1..].char_indices();
    while let Some((i, c)) = chars.next() {
        match c {
            '"' => {
                *at += 1 + i + 1;
                return Some(out);
            }
            '\\' => match chars.next()?.1 {
                'n' => out.push('\n'),
                't' => out.push('\t'),
                'r' => out.push('\r'),
                'b' => out.push('\u{8}'),
                'f' => out.push('\u{c}'),
                'u' => {
                    let hex: String = (0..4).filter_map(|_| chars.next().map(|(_, c)| c)).collect();
                    let mut code = u32::from_str_radix(&hex, 16).ok()?;
                    if (0xD800..0xDC00).contains(&code) {
                        let rest = chars.as_str();
                        if let Some(low) = rest.strip_prefix("\\u").and_then(|r| r.get(..4)) {
                            let low = u32::from_str_radix(low, 16).ok()?;
                            // A bad low surrogate (below 0xDC00) is a bad escape, not an underflow.
                            code = 0x10000 + ((code - 0xD800) << 10) + low.checked_sub(0xDC00)?;
                            for _ in 0..6 {
                                chars.next();
                            }
                        }
                    }
                    out.push(char::from_u32(code)?);
                }
                other => out.push(other),
            },
            c => out.push(c),
        }
    }
    None
}

/// The string member called name of an event line (a flat JSON object); "" when missing.
pub fn member(json: &str, name: &str) -> String {
    let key = quote(name);
    let mut from = 0;
    while let Some(found) = json[from..].find(&key) {
        let mut at = from + found;
        // a key starts after "{" or ",", not inside a value
        let before = json[..at].trim_end();
        let is_key = before.ends_with('{') || before.ends_with(',');
        at += key.len();
        let rest = json[at..].trim_start();
        if is_key && rest.starts_with(':') {
            let mut value_at = json.len() - rest.len() + 1;
            while json.as_bytes().get(value_at).is_some_and(|b| b.is_ascii_whitespace()) {
                value_at += 1;
            }
            return string_at(json, &mut value_at).unwrap_or_default();
        }
        from = at;
    }
    String::new()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn members() {
        let event = r#"{"event":"did_save","path":"/p/a \"b\".tex","by":"plugin"}"#;
        assert_eq!(member(event, "event"), "did_save");
        assert_eq!(member(event, "path"), "/p/a \"b\".tex");
        assert_eq!(member(event, "by"), "plugin");
        assert_eq!(member(event, "none"), "");
        assert_eq!(member(r#"{"path":"x\"event\":\"no","event":"yes"}"#, "event"), "yes");
        assert_eq!(member(r#"{"path": "ç🙂"}"#, "path"), "ç🙂");
        assert_eq!(member(r#"{"path": "\ud83d\ude42"}"#, "path"), "🙂");
        assert_eq!(member(r#"{"path": "\ud83d\u0041"}"#, "path"), ""); // a bad low surrogate
    }

    #[test]
    fn quoting() {
        assert_eq!(quote("a\"b\\c\nd\u{1}"), "\"a\\\"b\\\\c\\nd\\u0001\"");
    }
}

// The start program's control channel and finding programs -----------------------------------------

/// Listens beside t-code's socket, at path, for the words the plugin's own commands send there
/// (control_send), and gives each to on_word on a thread of its own. A Unix socket; on Windows, which
/// Rust's standard library gives none, a loopback TCP port written into the file at path, each word
/// after the plugin's token (other users of the machine can reach a port). False when it cannot.
pub fn control_listen(path: &str, on_word: impl Fn(&str) + Send + 'static) -> bool {
    use std::io::Read;
    let _ = std::fs::remove_file(path); // the last project's
    #[cfg(unix)]
    let Ok(listener) = std::os::unix::net::UnixListener::bind(path) else {
        return false;
    };
    #[cfg(not(unix))]
    let listener = match std::net::TcpListener::bind("127.0.0.1:0") {
        Ok(l) if l.local_addr().is_ok_and(|a| std::fs::write(path, a.port().to_string()).is_ok()) => l,
        _ => return false,
    };
    std::thread::spawn(move || {
        for stream in listener.incoming() {
            let Ok(stream) = stream else { continue };
            let mut text = String::new();
            let _ = stream.take(128).read_to_string(&mut text);
            #[cfg(not(unix))]
            let Some(text) =
                text.strip_prefix(&format!("{} ", std::env::var("TCODE_PLUGIN_TOKEN").unwrap_or_default()))
            else {
                continue;
            };
            on_word(text.trim());
        }
    });
    true
}

/// Sends word to the start program's control_listen at path.
pub fn control_send(path: &str, word: &str) -> io::Result<()> {
    #[cfg(unix)]
    return std::os::unix::net::UnixStream::connect(path)?.write_all(word.as_bytes());
    #[cfg(not(unix))]
    {
        let port: u16 = std::fs::read_to_string(path)?.trim().parse().map_err(io::Error::other)?;
        let token = std::env::var("TCODE_PLUGIN_TOKEN").unwrap_or_default();
        std::net::TcpStream::connect(("127.0.0.1", port))?.write_all(format!("{token} {word}").as_bytes())
    }
}

/// Whether p is a program t-code can start: executable on Unix; on Windows any file (name.exe,
/// name.cmd).
fn is_program(p: &std::path::Path) -> bool {
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        p.metadata().is_ok_and(|m| m.is_file() && m.permissions().mode() & 0o111 != 0)
    }
    #[cfg(not(unix))]
    p.is_file()
}

/// The program name on PATH, else at one of home_places under the home folder; on Windows as
/// name.exe or name.cmd too (npm installs the latter).
pub fn find_program(name: &str, home_places: &[&str]) -> Option<std::path::PathBuf> {
    let suffixes: &[&str] = if cfg!(windows) { &[".exe", ".cmd", ""] } else { &[""] };
    let with_suffixes = |p: std::path::PathBuf| {
        suffixes.iter().map(|s| std::path::PathBuf::from(format!("{}{s}", p.display()))).find(|p| is_program(p))
    };
    let path = std::env::var_os("PATH").unwrap_or_default();
    if let Some(found) = std::env::split_paths(&path).find_map(|dir| with_suffixes(dir.join(name))) {
        return Some(found);
    }
    let home = std::env::var_os("HOME").or_else(|| std::env::var_os("USERPROFILE"))?;
    home_places.iter().find_map(|place| with_suffixes(std::path::PathBuf::from(&home).join(place)))
}
