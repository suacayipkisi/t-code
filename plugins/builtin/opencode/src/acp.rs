//! The Agent Client Protocol as the chat needs it, without talking to anyone: the JSON-RPC lines
//! written to the agent, its session options turned into the panel's menus, and its session updates
//! turned into the Markdown the panel shows. The same file in each of t-code's ACP agent plugins.

use crate::attach::{self, Attachment, Content};
use crate::json::Json;
use crate::tcode::quote;

/// A JSON-RPC request line.
pub fn request(id: u64, method: &str, params: &str) -> String {
    format!(r#"{{"jsonrpc":"2.0","id":{id},"method":{},"params":{params}}}"#, quote(method))
}

/// A JSON-RPC notification line.
pub fn notification(method: &str, params: &str) -> String {
    format!(r#"{{"jsonrpc":"2.0","method":{},"params":{params}}}"#, quote(method))
}

/// The answer to one of the agent's requests (id as it sent it, JSON).
pub fn response(id: &str, result: &str) -> String {
    format!(r#"{{"jsonrpc":"2.0","id":{id},"result":{result}}}"#)
}

/// The error answer to one of the agent's requests t-code does not take.
pub fn error_response(id: &str, code: i64, message: &str) -> String {
    format!(r#"{{"jsonrpc":"2.0","id":{id},"error":{{"code":{code},"message":{}}}}}"#, quote(message))
}

/// initialize: protocol 1; the agent reads and writes files and runs commands itself.
pub fn initialize(id: u64) -> String {
    request(
        id,
        "initialize",
        r#"{"protocolVersion":1,"clientCapabilities":{"fs":{"readTextFile":false,"writeTextFile":false},"terminal":false},"clientInfo":{"name":"t-code","version":"1"}}"#,
    )
}

pub fn new_session(id: u64, cwd: &str) -> String {
    request(id, "session/new", &format!(r#"{{"cwd":{},"mcpServers":[]}}"#, quote(cwd)))
}

pub fn set_option(id: u64, session: &str, option: &str, value: &str) -> String {
    request(
        id,
        "session/set_config_option",
        &format!(r#"{{"sessionId":{},"configId":{},"value":{}}}"#, quote(session), quote(option), quote(value)),
    )
}

pub fn cancel(session: &str) -> String {
    notification("session/cancel", &format!(r#"{{"sessionId":{}}}"#, quote(session)))
}

/// path as a file: URI; a Windows path ("C:/dev/x", "C:\\dev\\x") as file:///C:/dev/x.
fn file_uri(path: &str) -> String {
    let path = if cfg!(windows) { path.replace('\\', "/") } else { path.to_string() };
    format!("file://{}{path}", if path.starts_with('/') { "" } else { "/" })
}

/// The prompt's content blocks: the text, then each attachment (a picture as an image when the agent
/// takes pictures, a small text file as an embedded resource, anything else as a link to its file).
pub fn prompt_blocks(text: &str, attached: &[Attachment], pictures: bool) -> Vec<String> {
    let mut blocks = vec![format!(r#"{{"type":"text","text":{}}}"#, quote(text))];
    for a in attached {
        let uri = file_uri(&a.path);
        let name = std::path::Path::new(&a.path).file_name().map_or(a.path.clone(), |n| n.to_string_lossy().into());
        blocks.push(match attach::content(a) {
            Content::Picture(bytes) if pictures => format!(
                r#"{{"type":"image","mimeType":{},"data":"{}","uri":{}}}"#,
                quote(&a.mime),
                attach::base64(&bytes),
                quote(&uri)
            ),
            Content::Text(text) => format!(
                r#"{{"type":"resource","resource":{{"uri":{},"mimeType":{},"text":{}}}}}"#,
                quote(&uri),
                quote(if a.mime.is_empty() { "text/plain" } else { &a.mime }),
                quote(&text)
            ),
            _ => format!(r#"{{"type":"resource_link","uri":{},"name":{}}}"#, quote(&uri), quote(&name)),
        });
    }
    blocks
}

pub fn prompt(id: u64, session: &str, blocks: &[String]) -> String {
    request(id, "session/prompt", &format!(r#"{{"sessionId":{},"prompt":[{}]}}"#, quote(session), blocks.join(",")))
}

/// The answer to a permission question: the option picked, or none (Stop, the panel closed).
pub fn permission_answer(id: &str, option: Option<&str>) -> String {
    match option {
        Some(option) => {
            response(id, &format!(r#"{{"outcome":{{"outcome":"selected","optionId":{}}}}}"#, quote(option)))
        }
        None => response(id, r#"{"outcome":{"outcome":"cancelled"}}"#),
    }
}

/// One choice of a session option: its value, its name and what it says about itself.
#[derive(Clone, Debug, PartialEq)]
pub struct Value {
    pub value: String,
    pub name: String,
    pub description: String,
}

/// A session option the agent offers (a select): the model, the thinking level, the mode, ...
#[derive(Clone, Debug, PartialEq)]
pub struct Option_ {
    pub id: String,
    pub name: String,
    pub category: String,
    pub current: String,
    pub values: Vec<Value>,
}

/// The select options of session/new's (or set_config_option's) "configOptions".
pub fn options(config: &Json) -> Vec<Option_> {
    config
        .array()
        .iter()
        .filter(|o| o.get("type").str() == Some("select"))
        .filter_map(|o| {
            let values: Vec<Value> = o
                .get("options")
                .array()
                .iter()
                .filter_map(|v| {
                    let value = v.get("value").str()?.to_string();
                    let name = v.get("name").str().unwrap_or(&value).to_string();
                    Some(Value { value, name, description: v.get("description").str().unwrap_or("").to_string() })
                })
                .collect();
            if values.is_empty() {
                return None;
            }
            Some(Option_ {
                id: o.get("id").str()?.to_string(),
                name: o.get("name").str().unwrap_or("").to_string(),
                category: o.get("category").str().unwrap_or("").to_string(),
                current: o.get("currentValue").str().unwrap_or("").to_string(),
                values,
            })
        })
        .collect()
}

impl Option_ {
    /// The value a menu item's name stands for.
    pub fn value_named(&self, name: &str) -> Option<&str> {
        self.values.iter().find(|v| v.name == name).map(|v| v.value.as_str())
    }

    pub fn name_of(&self, value: &str) -> Option<&str> {
        self.values.iter().find(|v| v.value == value).map(|v| v.name.as_str())
    }

    pub fn is_mode(&self) -> bool {
        self.category == "mode"
    }
}

/// The icon for a mode, by its id and name.
pub fn mode_icon(value: &str) -> &'static str {
    match value {
        "plan" => "tcode-mode-plan-symbolic",
        "auto" | "yolo" | "bypassPermissions" => "tcode-mode-auto-symbolic",
        "ask" | "default" | "chat" => "tcode-mode-ask-symbolic",
        "read" | "read-only" => "tcode-mode-read-symbolic",
        _ => "tcode-mode-edit-symbolic",
    }
}

/// The icon for a thinking level, by its value.
pub fn level_icon(value: &str) -> &'static str {
    match value {
        "minimal" | "low" => "tcode-effort-low-symbolic",
        "medium" => "tcode-effort-medium-symbolic",
        "high" => "tcode-effort-high-symbolic",
        "xhigh" | "extra" => "tcode-effort-xhigh-symbolic",
        "max" => "tcode-effort-max-symbolic",
        _ => "tcode-effort-symbolic",
    }
}

/// The icon of a select (for its items without their own) by the option's category.
pub fn select_icon(option: &Option_) -> &'static str {
    match option.category.as_str() {
        "model" => "tcode-model-symbolic",
        "thought_level" => "tcode-effort-symbolic",
        _ => "tcode-settings-symbolic",
    }
}

/// A menu item (tapi_1_3) with its icon and the line under its name.
pub fn item(value: &str, icon: &str, detail: &str) -> String {
    format!(r#"{{"value":{},"icon":{},"detail":{}}}"#, quote(value), quote(icon), quote(detail))
}

/// What a menu item says under its name: the option's description, or its value when it differs from the
/// name (a model's id).
fn detail(option: &Option_, v: &Value) -> String {
    if !v.description.is_empty() {
        v.description.clone()
    } else if v.value != v.name && option.category == "model" {
        v.value.clone()
    } else {
        String::new()
    }
}

/// view-open's "selects" and "modes" (with "mode") for the options: the mode option goes into the modes,
/// the others into menus of their own, each starting at current (by option id) or the agent's own.
pub fn menus(
    options: &[Option_],
    current: &dyn Fn(&str) -> Option<String>,
) -> (Vec<String>, Option<(Vec<String>, String)>) {
    let mut selects = Vec::new();
    let mut modes = None;
    for o in options {
        let picked = current(&o.id).filter(|v| o.name_of(v).is_some()).unwrap_or_else(|| o.current.clone());
        let picked = o.name_of(&picked).unwrap_or(&o.values[0].name).to_string();
        if o.is_mode() && modes.is_none() {
            let items = o.values.iter().map(|v| item(&v.name, mode_icon(&v.value), &detail(o, v))).collect();
            modes = Some((items, picked));
            continue;
        }
        let items: Vec<String> = o
            .values
            .iter()
            .map(|v| {
                let icon = if o.category == "thought_level" { level_icon(&v.value) } else { "" };
                item(&v.name, icon, &detail(o, v))
            })
            .collect();
        selects.push(format!(
            r#"{{"id":{},"label":{},"icon":{},"items":[{}],"value":{}}}"#,
            quote(&o.id),
            quote(if o.name.is_empty() { &o.id } else { &o.name }),
            quote(select_icon(o)),
            items.join(","),
            quote(&picked)
        ));
    }
    (selects, modes)
}

/// What a session update adds to the panel.
#[derive(Debug, PartialEq)]
pub enum Shown {
    /// Answer text, streamed.
    Text(String),
    /// What the agent is thinking, for the busy line.
    Thought(String),
    /// A tool call's line (its id, the Markdown), and what the busy line says meanwhile.
    Tool(String, String, String),
    /// A tool call finished: its id, the Markdown to add (a diff, a failure; "" for nothing).
    ToolDone(String, String),
    /// The agent's plan, as a Markdown task list.
    Plan(String),
    /// The slash commands the agent offers: name and description.
    Commands(Vec<(String, String)>),
    /// A session option changed on the agent's side: option id, value.
    Option(String, String),
    Nothing,
}

/// A tool call's content as Markdown: diffs as diff blocks, text as it is.
fn tool_content(content: &Json, root: &str) -> String {
    let mut out = String::new();
    for c in content.array() {
        match c.get("type").str() {
            Some("diff") => {
                let path = attach::relative(root, c.get("path").str().unwrap_or(""));
                let old = c.get("oldText").str().unwrap_or("");
                let new = c.get("newText").str().unwrap_or("");
                out += &format!("\n\n`{path}`\n\n```diff\n{}```", diff(old, new));
            }
            Some("content") => {
                if let Some(text) = c.get("content").get("text").str().filter(|t| !t.trim().is_empty()) {
                    let text: String = text.lines().take(20).collect::<Vec<_>>().join("\n");
                    out += &format!("\n\n```\n{text}\n```");
                }
            }
            _ => {}
        }
    }
    out
}

/// A plain line diff of a change: removed lines, then added ones, with the common start and end left out
/// (at most 40 lines of each).
pub fn diff(old: &str, new: &str) -> String {
    let (a, b): (Vec<&str>, Vec<&str>) = (old.lines().collect(), new.lines().collect());
    let start = a.iter().zip(&b).take_while(|(x, y)| x == y).count();
    let end = a[start..].iter().rev().zip(b[start..].iter().rev()).take_while(|(x, y)| x == y).count();
    let mut out = String::new();
    for line in a[start..a.len() - end].iter().take(40) {
        out += &format!("-{line}\n");
    }
    for line in b[start..b.len() - end].iter().take(40) {
        out += &format!("+{line}\n");
    }
    out
}

/// A tool call's title, its kind as a word when it has no title.
fn tool_title(update: &Json) -> String {
    let title = update.get("title").str().unwrap_or("").trim();
    if !title.is_empty() {
        return title.replace('\n', " ");
    }
    match update.get("kind").str().unwrap_or("") {
        "read" => "Reading",
        "edit" => "Editing",
        "delete" => "Deleting",
        "move" => "Moving",
        "search" => "Searching",
        "execute" => "Running a command",
        "think" => "Thinking",
        "fetch" => "Fetching",
        _ => "A tool",
    }
    .to_string()
}

/// What a session/update's "update" shows; root makes paths relative.
pub fn shown(update: &Json, root: &str) -> Shown {
    let text = || update.get("content").get("text").str().unwrap_or("").to_string();
    match update.get("sessionUpdate").str().unwrap_or("") {
        "agent_message_chunk" => Shown::Text(text()),
        "agent_thought_chunk" => Shown::Thought(text()),
        "tool_call" => {
            let id = update.get("toolCallId").str().unwrap_or("").to_string();
            let title = tool_title(update);
            let mut line = format!("\n\n*{}*", title.replace('*', "\\*"));
            if let Some(path) = update.get("locations").array().first().and_then(|l| l.get("path").str()) {
                let rel = attach::relative(root, path);
                if !title.contains(&rel) {
                    line += &format!(" `{rel}`");
                }
            }
            if update.get("status").str() == Some("failed") {
                line += " · *failed*";
            }
            line += &tool_content(update.get("content"), root);
            Shown::Tool(id, line, title)
        }
        "tool_call_update" => {
            let id = update.get("toolCallId").str().unwrap_or("").to_string();
            match update.get("status").str() {
                Some("completed") => Shown::ToolDone(id, tool_content(update.get("content"), root)),
                Some("failed") => {
                    Shown::ToolDone(id, format!(" · *failed*{}", tool_content(update.get("content"), root)))
                }
                _ => Shown::Nothing,
            }
        }
        "plan" => {
            let lines: Vec<String> = update
                .get("entries")
                .array()
                .iter()
                .map(|e| {
                    let done = if e.get("status").str() == Some("completed") { "x" } else { " " };
                    format!("- [{done}] {}", e.get("content").str().unwrap_or("").replace('\n', " "))
                })
                .collect();
            if lines.is_empty() {
                Shown::Nothing
            } else {
                Shown::Plan(lines.join("\n"))
            }
        }
        "available_commands_update" => Shown::Commands(
            update
                .get("availableCommands")
                .array()
                .iter()
                .filter_map(|c| {
                    Some((c.get("name").str()?.to_string(), c.get("description").str().unwrap_or("").to_string()))
                })
                .collect(),
        ),
        "current_mode_update" => {
            Shown::Option("mode".into(), update.get("currentModeId").str().unwrap_or("").to_string())
        }
        _ => Shown::Nothing,
    }
}

/// A permission question: what the agent wants to do, and the options (id, name) to answer with.
pub fn permission(params: &Json, root: &str) -> (String, Vec<(String, String)>) {
    let call = params.get("toolCall");
    let mut text = format!("**{}**", tool_title(call).replace('*', "\\*"));
    if let Some(path) = call.get("locations").array().first().and_then(|l| l.get("path").str()) {
        text += &format!(" `{}`", attach::relative(root, path));
    }
    text += &tool_content(call.get("content"), root);
    let options = params
        .get("options")
        .array()
        .iter()
        .filter_map(|o| Some((o.get("optionId").str()?.to_string(), o.get("name").str()?.to_string())))
        .collect();
    (text, options)
}

/// The /help text: the panel's own commands and the agent's.
pub fn help(commands: &[(String, String)]) -> String {
    let mut out = String::from(
        "\n\n**Commands** · `/new` or `/clear`: a new conversation · `/help`: this list. Others go to the agent:",
    );
    if commands.is_empty() {
        out += " it named none yet (it does after its first answer).";
    }
    for (name, description) in commands {
        let first = description.lines().next().unwrap_or("");
        let short: String = first.chars().take(100).collect();
        out += &format!("\n- `/{name}` {}{}", short, if first.chars().count() > 100 { "…" } else { "" });
    }
    out + "\n\n"
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::json;

    fn parse(text: &str) -> Json {
        json::parse(text).unwrap()
    }

    #[test]
    fn lines() {
        assert_eq!(
            set_option(3, "s", "model", "m"),
            r#"{"jsonrpc":"2.0","id":3,"method":"session/set_config_option","params":{"sessionId":"s","configId":"model","value":"m"}}"#
        );
        assert_eq!(cancel("s"), r#"{"jsonrpc":"2.0","method":"session/cancel","params":{"sessionId":"s"}}"#);
        assert_eq!(
            permission_answer("7", Some("allow")),
            r#"{"jsonrpc":"2.0","id":7,"result":{"outcome":{"outcome":"selected","optionId":"allow"}}}"#
        );
        assert_eq!(
            permission_answer("\"x\"", None),
            r#"{"jsonrpc":"2.0","id":"x","result":{"outcome":{"outcome":"cancelled"}}}"#
        );
        assert_eq!(
            prompt(4, "s", &prompt_blocks("hi", &[], true)),
            r#"{"jsonrpc":"2.0","id":4,"method":"session/prompt","params":{"sessionId":"s","prompt":[{"type":"text","text":"hi"}]}}"#
        );
    }

    #[test]
    fn attachments() {
        let dir = std::env::temp_dir().join(format!("t-code-acp-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let (png, txt, bin) = (dir.join("a.png"), dir.join("b.txt"), dir.join("c.bin"));
        std::fs::write(&png, b"\x89PNG").unwrap();
        std::fs::write(&txt, "hello").unwrap();
        std::fs::write(&bin, b"\x00").unwrap();
        let a = |p: &std::path::PathBuf, m: &str| Attachment { path: p.to_string_lossy().into(), mime: m.into() };
        let attached = [a(&png, "image/png"), a(&txt, "text/plain"), a(&bin, "application/octet-stream")];
        let blocks = prompt_blocks("look", &attached, true);
        let uri = |p: &std::path::PathBuf| file_uri(&p.to_string_lossy());
        assert_eq!(
            blocks[1],
            format!(r#"{{"type":"image","mimeType":"image/png","data":"iVBORw==","uri":"{}"}}"#, uri(&png))
        );
        assert_eq!(
            blocks[2],
            format!(
                r#"{{"type":"resource","resource":{{"uri":"{}","mimeType":"text/plain","text":"hello"}}}}"#,
                uri(&txt)
            )
        );
        assert_eq!(blocks[3], format!(r#"{{"type":"resource_link","uri":"{}","name":"c.bin"}}"#, uri(&bin)));
        // an agent without pictures gets a link to the file
        assert!(prompt_blocks("look", &attached[..1], false)[1].starts_with(r#"{"type":"resource_link""#));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    const CONFIG: &str = r#"[{"id":"model","name":"Model","category":"model","type":"select","currentValue":"g-neon","options":[{"value":"g-neon","name":"Gemini Neon"},{"value":"c-opus","name":"Claude Opus 5.5"}]},
        {"id":"thought_level","name":"Thinking Level","category":"thought_level","type":"select","currentValue":"high","options":[{"value":"low","name":"Low"},{"value":"high","name":"High"}]},
        {"id":"mode","name":"Mode","category":"mode","type":"select","currentValue":"default","options":[{"value":"default","name":"Default","description":"Asks first"},{"value":"plan","name":"Plan"}]},
        {"id":"other","type":"boolean"}]"#;

    #[test]
    fn menus_from_options() {
        let options = options(&parse(CONFIG));
        assert_eq!(options.len(), 3);
        assert_eq!(options[0].value_named("Claude Opus 5.5"), Some("c-opus"));
        let saved = |id: &str| (id == "model").then(|| "c-opus".to_string());
        let (selects, modes) = menus(&options, &saved);
        assert_eq!(
            selects[0],
            r#"{"id":"model","label":"Model","icon":"tcode-model-symbolic","items":[{"value":"Gemini Neon","icon":"","detail":"g-neon"},{"value":"Claude Opus 5.5","icon":"","detail":"c-opus"}],"value":"Claude Opus 5.5"}"#
        );
        assert!(selects[1].contains(r#"{"value":"Low","icon":"tcode-effort-low-symbolic","detail":""}"#));
        assert!(selects[1].ends_with(r#""value":"High"}"#));
        let (items, picked) = modes.unwrap();
        assert_eq!(items[0], r#"{"value":"Default","icon":"tcode-mode-ask-symbolic","detail":"Asks first"}"#);
        assert_eq!(items[1], r#"{"value":"Plan","icon":"tcode-mode-plan-symbolic","detail":""}"#);
        assert_eq!(picked, "Default");
        // a saved value the agent no longer has: its own
        let (selects, _) = menus(&options, &|_| Some("gone".to_string()));
        assert!(selects[0].ends_with(r#""value":"Gemini Neon"}"#));
    }

    #[test]
    fn updates() {
        let root = "/p";
        assert_eq!(
            shown(&parse(r#"{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"Hi"}}"#), root),
            Shown::Text("Hi".into())
        );
        assert_eq!(
            shown(
                &parse(
                    r#"{"sessionUpdate":"tool_call","toolCallId":"t1","title":"Read","kind":"read","status":"pending","locations":[{"path":"/p/src/a.c"}]}"#
                ),
                root
            ),
            Shown::Tool("t1".into(), "\n\n*Read* `src/a.c`".into(), "Read".into())
        );
        assert_eq!(
            shown(
                &parse(
                    r#"{"sessionUpdate":"tool_call_update","toolCallId":"t1","status":"completed","content":[{"type":"diff","path":"/p/a.c","oldText":"a\nb\nc\n","newText":"a\nB\nc\n"}]}"#
                ),
                root
            ),
            Shown::ToolDone("t1".into(), "\n\n`a.c`\n\n```diff\n-b\n+B\n```".into())
        );
        assert_eq!(
            shown(&parse(r#"{"sessionUpdate":"tool_call_update","toolCallId":"t1","status":"failed"}"#), root),
            Shown::ToolDone("t1".into(), " · *failed*".into())
        );
        assert_eq!(
            shown(
                &parse(
                    r#"{"sessionUpdate":"plan","entries":[{"content":"One","status":"completed"},{"content":"Two","status":"pending"}]}"#
                ),
                root
            ),
            Shown::Plan("- [x] One\n- [ ] Two".into())
        );
        assert_eq!(
            shown(
                &parse(
                    r#"{"sessionUpdate":"available_commands_update","availableCommands":[{"name":"compact","description":"Sum up"}]}"#
                ),
                root
            ),
            Shown::Commands(vec![("compact".into(), "Sum up".into())])
        );
        assert_eq!(shown(&parse(r#"{"sessionUpdate":"odd"}"#), root), Shown::Nothing);
    }

    #[test]
    fn permissions() {
        let params = parse(
            r#"{"sessionId":"s","toolCall":{"toolCallId":"t","title":"Run ls","kind":"execute"},"options":[{"optionId":"a","name":"Allow","kind":"allow_once"},{"optionId":"r","name":"Reject","kind":"reject_once"}]}"#,
        );
        let (text, options) = permission(&params, "/p");
        assert_eq!(text, "**Run ls**");
        assert_eq!(options, vec![("a".to_string(), "Allow".to_string()), ("r".to_string(), "Reject".to_string())]);
    }

    #[test]
    fn diffs() {
        assert_eq!(diff("x\ny\n", "x\ny\nz\n"), "+z\n");
        assert_eq!(diff("", "new\n"), "+new\n");
    }
}
