//! Files the user attached to a message in the panel (view_input's "attachments", tapi_1_3): what each
//! is to send (a picture's bytes, a small text file's text, or only its path) and how the panel names
//! them. The same file in each of t-code's agent plugins.

use crate::json::Json;
use std::path::Path;

/// The biggest picture sent as an image block (the API refuses bigger ones).
const PICTURE_MOST: u64 = 5 * 1024 * 1024;
/// The biggest text file put into the message; bigger ones are named for the agent to read.
const TEXT_MOST: u64 = 256 * 1024;

/// One attached file: its absolute path and its MIME type, as t-code guessed it.
#[derive(Clone, Debug, PartialEq)]
pub struct Attachment {
    pub path: String,
    pub mime: String,
}

/// The attachments of a view_input event (none without them).
pub fn from_event(event: &Json) -> Vec<Attachment> {
    event
        .get("attachments")
        .array()
        .iter()
        .filter_map(|a| {
            let path = a.get("path").str()?;
            Some(Attachment { path: path.to_string(), mime: a.get("type").str().unwrap_or("").to_string() })
        })
        .collect()
}

/// Whether an agent takes this MIME type as a picture.
pub fn is_picture(mime: &str) -> bool {
    matches!(mime, "image/png" | "image/jpeg" | "image/gif" | "image/webp")
}

/// path relative to root when it is inside it.
pub fn relative(root: &str, path: &str) -> String {
    match Path::new(path).strip_prefix(root) {
        Ok(rel) if !root.is_empty() && !rel.as_os_str().is_empty() => rel.to_string_lossy().into_owned(),
        _ => path.to_string(),
    }
}

/// Standard base64 with padding.
pub fn base64(bytes: &[u8]) -> String {
    const TABLE: &[u8; 64] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::with_capacity(bytes.len().div_ceil(3) * 4);
    for chunk in bytes.chunks(3) {
        let n =
            (chunk[0] as u32) << 16 | (*chunk.get(1).unwrap_or(&0) as u32) << 8 | *chunk.get(2).unwrap_or(&0) as u32;
        for i in 0..4 {
            if i <= chunk.len() {
                out.push(TABLE[(n >> (18 - 6 * i) & 63) as usize] as char);
            } else {
                out.push('=');
            }
        }
    }
    out
}

/// What an attachment is to send: a picture's bytes, a text file's text, or neither (too big, binary,
/// unreadable: named by its path).
pub enum Content {
    Picture(Vec<u8>),
    Text(String),
    Named,
}

pub fn content(a: &Attachment) -> Content {
    let size = std::fs::metadata(&a.path).map(|m| m.len()).unwrap_or(u64::MAX);
    if is_picture(&a.mime) && size <= PICTURE_MOST {
        if let Ok(bytes) = std::fs::read(&a.path) {
            return Content::Picture(bytes);
        }
    } else if !is_picture(&a.mime) && size <= TEXT_MOST {
        if let Ok(text) = std::fs::read(&a.path).map(String::from_utf8) {
            if let Ok(text) = text {
                if !text.contains('\0') {
                    return Content::Text(text);
                }
            }
        }
    }
    Content::Named
}

/// A text file's block text: the file in a <file> element with its path.
pub fn file_text(root: &str, path: &str, text: &str) -> String {
    format!("<file path=\"{}\">\n{}\n</file>", relative(root, path), text)
}

/// The line under the user's message in the panel naming what went with it ("" for nothing).
pub fn shown(attached: &[Attachment]) -> String {
    if attached.is_empty() {
        return String::new();
    }
    let names: Vec<String> = attached
        .iter()
        .map(|a| format!("`{}`", Path::new(&a.path).file_name().map_or(a.path.clone(), |n| n.to_string_lossy().into())))
        .collect();
    format!("\n>\n> *Attached:* {}", names.join(", "))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn base64_pads() {
        assert_eq!(base64(b""), "");
        assert_eq!(base64(b"f"), "Zg==");
        assert_eq!(base64(b"fo"), "Zm8=");
        assert_eq!(base64(b"foo"), "Zm9v");
        assert_eq!(base64(b"foobar"), "Zm9vYmFy");
        assert_eq!(base64(&[0xff, 0xfe, 0x00]), "//4A");
    }

    #[test]
    fn contents() {
        let dir = std::env::temp_dir().join(format!("t-code-attach-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let (png, txt, bin) = (dir.join("a.png"), dir.join("b.txt"), dir.join("c.bin"));
        std::fs::write(&png, b"\x89PNG").unwrap();
        std::fs::write(&txt, "hello").unwrap();
        std::fs::write(&bin, b"\x00\x01").unwrap();
        let one = |path: &std::path::PathBuf, mime: &str| {
            content(&Attachment { path: path.to_string_lossy().into(), mime: mime.into() })
        };
        assert!(matches!(one(&png, "image/png"), Content::Picture(b) if b == b"\x89PNG"));
        assert!(matches!(one(&txt, "text/plain"), Content::Text(t) if t == "hello"));
        assert!(matches!(one(&bin, "application/octet-stream"), Content::Named));
        let attached = [Attachment { path: png.to_string_lossy().into(), mime: "image/png".into() }];
        assert_eq!(shown(&attached), "\n>\n> *Attached:* `a.png`");
        assert_eq!(
            file_text(&dir.to_string_lossy(), &txt.to_string_lossy(), "hi"),
            "<file path=\"b.txt\">\nhi\n</file>"
        );
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn from_an_event() {
        let event = crate::json::parse(r#"{"attachments":[{"path":"/a.png","type":"image/png"},{"x":1}]}"#).unwrap();
        assert_eq!(from_event(&event), vec![Attachment { path: "/a.png".into(), mime: "image/png".into() }]);
    }
}
