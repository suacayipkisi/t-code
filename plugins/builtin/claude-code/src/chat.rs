//! What the chat needs that does not talk to t-code: claude's command line for each mode, model and
//! effort, the stream-json lines it writes turned into what the panel shows, and the lines written
//! back to it (the user's messages, the answers to its permission questions, an interrupt).

use crate::attach;
use crate::claude::{relative, tool_detail};
use crate::json::{self, Json};
use crate::tcode::quote;

/// The modes, in the order the panel lists them; the first is picked at first.
pub const MODES: [&str; 4] = ["Ask", "Read", "Plan", "Edit"];

/// What each mode does, under its name in the open menu, and its icon.
pub const MODE_LOOKS: [(&str, &str); 4] = [
    ("tcode-mode-ask-symbolic", "Answers from the conversation, reads no files"),
    ("tcode-mode-read-symbolic", "Reads the project, changes nothing"),
    ("tcode-mode-plan-symbolic", "Looks around and plans; changes nothing until you allow it"),
    ("tcode-mode-edit-symbolic", "Reads and changes files"),
];

/// The model menu: what it shows, and claude's --model for it ("": Claude Code's own default).
pub const MODELS: [(&str, &str); 5] = [
    ("Default model", ""),
    ("Claude Fable 5.2", "claude-fable-5-2"),
    ("Claude Opus 5.5", "claude-opus-5-5"),
    ("Claude Sonnet 5.5", "claude-sonnet-5-5"),
    ("Claude Haiku 5.5", "claude-haiku-5-5"),
];

/// What the open model menu says under each name.
pub const MODEL_DETAILS: [&str; 5] = [
    "Claude Code's own choice (your settings)",
    "claude-fable-5-2",
    "claude-opus-5-5",
    "claude-sonnet-5-5",
    "claude-haiku-5-5",
];

/// The names the model menu had before 0.4.0, as saved then, and the ones they are now.
const OLD_MODELS: [(&str, &str); 4] = [
    ("Fable", "Claude Fable 5.2"),
    ("Opus", "Claude Opus 5.5"),
    ("Sonnet", "Claude Sonnet 5.5"),
    ("Haiku", "Claude Haiku 5.5"),
];

/// The effort menu: what it shows, and claude's --effort level for it ("": Claude Code's own default).
pub const EFFORTS: [(&str, &str); 6] = [
    ("Default effort", ""),
    ("Low", "low"),
    ("Medium", "medium"),
    ("High", "high"),
    ("Extra high", "xhigh"),
    ("Max", "max"),
];

/// The effort menu's icons and what it says under each level.
pub const EFFORT_LOOKS: [(&str, &str); 6] = [
    ("tcode-effort-symbolic", "Claude Code's own choice (your settings)"),
    ("tcode-effort-low-symbolic", "Quick answers, little thinking"),
    ("tcode-effort-medium-symbolic", "Some thinking"),
    ("tcode-effort-high-symbolic", "Thinks it through"),
    ("tcode-effort-xhigh-symbolic", "Thinks longer"),
    ("tcode-effort-max-symbolic", "The longest thinking: slowest, uses the most"),
];

/// The value a menu's label stands for ("" for a label it does not have).
pub fn flag(table: &[(&'static str, &'static str)], label: &str) -> &'static str {
    table.iter().find(|(l, _)| *l == label).map_or("", |(_, value)| value)
}

/// What a message runs with: the mode, the model and the effort, as the panel's menus name them.
#[derive(Clone, Debug, PartialEq)]
pub struct Choice {
    pub mode: String,
    pub model: String,
    pub effort: String,
}

impl Default for Choice {
    fn default() -> Choice {
        Choice { mode: MODES[0].into(), model: MODELS[0].0.into(), effort: EFFORTS[0].0.into() }
    }
}

impl Choice {
    /// The choice saved as "key=value" lines, what is not known left at its default.
    pub fn parse(text: &str) -> Choice {
        let mut choice = Choice::default();
        for line in text.lines() {
            match line.split_once('=') {
                Some(("mode", v)) if MODES.contains(&v) => choice.mode = v.into(),
                Some(("model", v)) if MODELS.iter().any(|(l, _)| *l == v) => choice.model = v.into(),
                Some(("model", v)) => {
                    if let Some((_, now)) = OLD_MODELS.iter().find(|(old, _)| *old == v) {
                        choice.model = now.to_string();
                    }
                }
                Some(("effort", v)) if EFFORTS.iter().any(|(l, _)| *l == v) => choice.effort = v.into(),
                _ => {}
            }
        }
        choice
    }

    pub fn write(&self) -> String {
        format!("mode={}\nmodel={}\neffort={}\n", self.mode, self.model, self.effort)
    }

    /// claude's --model and --effort arguments for it (none for the defaults).
    pub fn model_arguments(&self) -> Vec<String> {
        let mut args = Vec::new();
        let model = flag(&MODELS, &self.model);
        if !model.is_empty() {
            args.extend(["--model".to_string(), model.to_string()]);
        }
        let effort = flag(&EFFORTS, &self.effort);
        if !effort.is_empty() {
            args.extend(["--effort".to_string(), effort.to_string()]);
        }
        args
    }
}

/// What the panel says before the first message.
pub const WELCOME: &str = "**Claude Agent** runs Claude Code, Anthropic's own command-line program, in this panel.\n\n\
> **Sign in first, in a terminal:** run `claude` and sign in with your own Claude account (Pro, Max, Team or \
Enterprise) or your Anthropic API key (`/login`), or run `claude auth login`. t-code never sees, keeps or sends \
your sign-in: Claude Code does that itself.\n\n\
Pick beside the box:\n\n\
- **Mode** · **Ask**: answers from what you write, without looking at files. **Read**: reads the file open in \
the editor, and other files when the question needs them. **Plan**: looks around and writes a plan, changing \
nothing until you allow it. **Edit**: reads and changes files.\n\
- **Model** and **effort**: Claude Code's own settings unless you pick others.\n\n\
Commands, and anything your Claude Code settings do not allow already, ask you first. `/compact` sums up a long \
conversation, `/clear` starts a new one, `/help` lists the rest. [New chat](view:new \"Start a new conversation\")";

const PROMPT: &str = "You answer in a side panel of the t-code editor, which shows Markdown. Name places in the \
code as path:line, relative to the project folder.";

const READ_PROMPT: &str = " Start from the file open in the editor; read other files only when the question \
needs them.";

const ASK_PROMPT: &str = " You have no tools in this mode and cannot read files: answer from the conversation. When \
the answer needs a file's content, say so in one sentence and suggest the Read mode.";

/// claude's arguments for a conversation with choice, resuming session when there is one.
pub fn arguments(choice: &Choice, session: Option<&str>) -> Vec<String> {
    let mut args: Vec<String> = [
        "-p",
        "--input-format",
        "stream-json",
        "--output-format",
        "stream-json",
        "--verbose",
        "--include-partial-messages",
        "--permission-prompt-tool",
        "stdio",
    ]
    .iter()
    .map(|s| s.to_string())
    .collect();
    let mut prompt = PROMPT.to_string();
    match choice.mode.as_str() {
        "Edit" => args.extend(["--permission-mode".into(), "acceptEdits".into()]),
        "Plan" => args.extend(["--permission-mode".into(), "plan".into()]),
        "Read" => {
            args.extend(["--tools".into(), "Read,Grep,Glob".into()]);
            prompt += READ_PROMPT;
        }
        _ => {
            args.extend(["--tools".into(), String::new()]);
            prompt += ASK_PROMPT;
        }
    }
    args.extend(choice.model_arguments());
    args.extend(["--append-system-prompt".into(), prompt]);
    if let Some(id) = session {
        args.extend(["--resume".into(), id.to_string()]);
    }
    args
}

/// The line that sends text to claude as the user's message.
pub fn user_message(text: &str) -> String {
    format!(r#"{{"type":"user","message":{{"role":"user","content":{}}}}}"#, quote(text))
}

/// The Messages API content blocks for the attachments (JSON), and the paths (relative to root) of those
/// sent only by name.
fn content_blocks(attached: &[attach::Attachment], root: &str) -> (Vec<String>, Vec<String>) {
    let (mut blocks, mut named) = (Vec::new(), Vec::new());
    for a in attached {
        match attach::content(a) {
            attach::Content::Picture(bytes) => blocks.push(format!(
                r#"{{"type":"image","source":{{"type":"base64","media_type":{},"data":"{}"}}}}"#,
                quote(&a.mime),
                attach::base64(&bytes)
            )),
            attach::Content::Text(text) => {
                blocks.push(format!(r#"{{"type":"text","text":{}}}"#, quote(&attach::file_text(root, &a.path, &text))))
            }
            attach::Content::Named => named.push(attach::relative(root, &a.path)),
        }
    }
    (blocks, named)
}

/// The line that sends text with the files attached to it: pictures as image blocks, small text files
/// in text blocks, others named by their path for claude to read.
pub fn user_message_with(text: &str, attached: &[attach::Attachment], root: &str) -> String {
    if attached.is_empty() {
        return user_message(text);
    }
    let (blocks, named) = content_blocks(attached, root);
    let mut text = text.to_string();
    if !named.is_empty() {
        text += &format!("\n\nAttached files (read them when needed): {}", named.join(", "));
    }
    let mut content = vec![format!(r#"{{"type":"text","text":{}}}"#, quote(&text))];
    content.extend(blocks);
    format!(r#"{{"type":"user","message":{{"role":"user","content":[{}]}}}}"#, content.join(","))
}

/// The line that asks claude to stop the turn it is in (it answers with the turn's end).
pub fn interrupt(request: &str) -> String {
    format!(r#"{{"type":"control_request","request_id":{},"request":{{"subtype":"interrupt"}}}}"#, quote(request))
}

/// The user's answer to a permission question.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Answer {
    Allow,
    /// Allowed, and Claude Code's own suggestions for not asking again taken (its permission rules).
    Always,
    Deny,
}

/// The suggestions Always allow takes: permission rules and folders, never a change of mode (which
/// would allow more than the question asked about).
pub fn lasting(suggestions: &Json) -> Json {
    Json::Array(suggestions.array().iter().filter(|s| s.get("type").str() != Some("setMode")).cloned().collect())
}

/// The choices a permission question offers: Always allow only when claude suggested rules for it.
pub fn choices(suggestions: &Json) -> Vec<&'static str> {
    if suggestions.array().is_empty() {
        vec!["Allow", "Deny"]
    } else {
        vec!["Allow", "Always allow", "Deny"]
    }
}

pub fn answer(choice: &str) -> Answer {
    match choice {
        "Allow" => Answer::Allow,
        "Always allow" => Answer::Always,
        _ => Answer::Deny,
    }
}

/// The line that answers claude's permission question request: allowed with its input as it was
/// (and, always, its suggested rules added), or denied.
pub fn permission(request: &str, answer: Answer, input: &Json, suggestions: &Json) -> String {
    let answer = match answer {
        Answer::Allow => format!(r#"{{"behavior":"allow","updatedInput":{}}}"#, input.write()),
        Answer::Always => format!(
            r#"{{"behavior":"allow","updatedInput":{},"updatedPermissions":{}}}"#,
            input.write(),
            suggestions.write()
        ),
        Answer::Deny => r#"{"behavior":"deny","message":"The user said no in t-code."}"#.to_string(),
    };
    format!(
        r#"{{"type":"control_response","response":{{"subtype":"success","request_id":{},"response":{answer}}}}}"#,
        quote(request)
    )
}

/// The user's message as the transcript shows it: a rule, who, the mode (and a model or effort that
/// is not the default), the text quoted.
pub fn user_block(text: &str, choice: &Choice, attached: &[attach::Attachment]) -> String {
    let mut who = format!("**You** · {}", choice.mode);
    if !flag(&MODELS, &choice.model).is_empty() {
        who += &format!(" · {}", choice.model);
    }
    if !flag(&EFFORTS, &choice.effort).is_empty() {
        who += &format!(" · {} effort", choice.effort);
    }
    let quoted: Vec<String> = text.lines().map(|line| format!("> {line}")).collect();
    format!("\n\n---\n\n{who}\n\n{}{}\n\n", quoted.join("\n"), attach::shown(attached))
}

/// Where a permission rule would be kept, in words.
fn destination(name: &str) -> &str {
    match name {
        "session" => "for this conversation",
        "localSettings" => "in this project, for you",
        "projectSettings" => "in this project",
        "userSettings" => "in every project",
        _ => "",
    }
}

/// What "Always allow" would keep, from claude's permission suggestions ("Bash(ls:*) in this project").
pub fn always_text(suggestions: &Json) -> Option<String> {
    let mut parts = Vec::new();
    for s in suggestions.array() {
        let place = destination(s.get("destination").str().unwrap_or(""));
        match s.get("type").str().unwrap_or("") {
            "addRules" | "replaceRules" => {
                let rules: Vec<String> = s
                    .get("rules")
                    .array()
                    .iter()
                    .map(|r| {
                        let tool = r.get("toolName").str().unwrap_or("?");
                        match r.get("ruleContent").str() {
                            Some(content) if !content.is_empty() => format!("{tool}({content})"),
                            _ => tool.to_string(),
                        }
                    })
                    .collect();
                if !rules.is_empty() {
                    parts.push(format!("{} {place}", rules.join(", ")).trim_end().to_string());
                }
            }
            "setMode" => parts.push(format!("the {} mode", s.get("mode").str().unwrap_or("?"))),
            "addDirectories" => {
                let dirs: Vec<&str> = s.get("directories").array().iter().filter_map(|d| d.str()).collect();
                parts.push(format!("access to {}", dirs.join(", ")));
            }
            _ => {}
        }
    }
    (!parts.is_empty()).then(|| parts.join("; "))
}

/// What the panel asks when claude wants to use a tool.
pub fn question(tool: &str, input: &Json, suggestions: &Json) -> String {
    let mut text = match tool_detail(input) {
        Some(detail) => format!("Claude wants to use {tool}:\n{detail}"),
        None => format!("Claude wants to use {tool}."),
    };
    if let Some(always) = always_text(suggestions) {
        text += &format!("\nAlways allow keeps: {always}");
    }
    text
}

/// A fence for a code block holding text: longer than any run of backticks in it.
fn fence(text: &str) -> String {
    let mut longest = 0;
    let mut run = 0;
    for c in text.chars() {
        run = if c == '`' { run + 1 } else { 0 };
        longest = longest.max(run);
    }
    "`".repeat((longest + 1).max(3))
}

const DIFF_LINES: usize = 60;

/// The change from old to new as a diff block: the old lines, then the new ones.
pub fn diff(old: &str, new: &str) -> String {
    let mut lines: Vec<String> = Vec::new();
    if !old.is_empty() {
        lines.extend(old.lines().map(|l| format!("-{l}")));
    }
    if !new.is_empty() {
        lines.extend(new.lines().map(|l| format!("+{l}")));
    }
    let more = lines.len().saturating_sub(DIFF_LINES);
    lines.truncate(DIFF_LINES);
    let body = lines.join("\n");
    let fence = fence(&body);
    let mut out = format!("{fence}diff\n{body}\n{fence}\n");
    if more > 0 {
        out += &format!("\n*… {more} more line(s)*\n");
    }
    out
}

/// The to-do list claude keeps (TodoWrite), as a task list.
fn todos(input: &Json) -> String {
    let mut out = String::from("**To do**\n\n");
    for todo in input.get("todos").array() {
        let content = todo.get("content").str().unwrap_or("").replace('\n', " ");
        match todo.get("status").str() {
            Some("completed") => out += &format!("- [x] {content}\n"),
            Some("in_progress") => {
                let active = todo.get("activeForm").str().filter(|a| !a.is_empty()).unwrap_or(&content).to_string();
                out += &format!("- [ ] **{}**\n", active.replace('\n', " "));
            }
            _ => out += &format!("- [ ] {content}\n"),
        }
    }
    out
}

/// What the transcript shows for a tool claude uses: one line, a file change as a diff, the to-do
/// list as a task list.
pub fn tool_note(root: &str, name: &str, input: &Json) -> String {
    let header = |detail: Option<String>| {
        let detail = detail.map(|d| format!(" {}", relative(root, &d))).unwrap_or_default();
        format!("\n\n`› {name}{}`\n\n", detail.replace('`', "'"))
    };
    let file = input.get("file_path").str().map(str::to_string);
    let text = |key: &str| input.get(key).str().unwrap_or("").to_string();
    match name {
        "TodoWrite" => format!("\n\n{}\n", todos(input)),
        "Edit" => header(file) + &diff(&text("old_string"), &text("new_string")) + "\n",
        "Write" => header(file) + &diff("", &text("content")) + "\n",
        "MultiEdit" => {
            let mut out = header(file);
            for edit in input.get("edits").array() {
                out += &diff(edit.get("old_string").str().unwrap_or(""), edit.get("new_string").str().unwrap_or(""));
                out += "\n";
            }
            out
        }
        _ => header(tool_detail(input)),
    }
}

/// A number of tokens, short: 950, 12.3k, 1.2M.
fn tokens(n: f64) -> String {
    if n >= 1e6 {
        format!("{:.1}M", n / 1e6)
    } else if n >= 1e3 {
        format!("{:.1}k", n / 1e3)
    } else {
        format!("{n:.0}")
    }
}

/// A turn's time, tokens and price from its result line: "12.3 s · 15.2k in · 420 out · $0.0123 at API
/// prices"; what the line does not have is left out.
pub fn turn_info(result: &Json) -> String {
    let mut parts = Vec::new();
    if let Some(ms) = result.get("duration_ms").number() {
        parts.push(format!("{:.1} s", ms / 1000.0));
    }
    let usage = result.get("usage");
    if let Some(input) = usage.get("input_tokens").number() {
        let cached = usage.get("cache_read_input_tokens").number().unwrap_or(0.0)
            + usage.get("cache_creation_input_tokens").number().unwrap_or(0.0);
        parts.push(format!("{} in", tokens(input + cached)));
    }
    if let Some(output) = usage.get("output_tokens").number() {
        parts.push(format!("{} out", tokens(output)));
    }
    if let Some(cost) = result.get("total_cost_usd").number().filter(|c| *c > 0.0) {
        parts.push(format!("${cost:.4} at API prices"));
    }
    parts.join(" · ")
}

/// What a line of claude's output means for the panel.
#[derive(Debug, PartialEq)]
pub enum Action {
    /// Text of claude's answer, added to the transcript (and what Copy answer copies).
    Text(String),
    /// Text about the answer (a tool used, a change, the to-do list): added, not copied.
    Note(String),
    /// What claude is doing now, for the busy line.
    Busy(String),
    /// A permission question: its request id, the tool, its input and claude's suggested rules.
    Ask { request: String, tool: String, input: Json, suggestions: Json },
    /// claude's session id, to resume the conversation with.
    Session(String),
    /// The slash commands claude knows.
    Commands(Vec<String>),
    /// The turn ended, with claude's error when it failed, and its time, tokens and price.
    Done { error: Option<String>, info: String },
}

/// Reads claude's stream-json lines: the answer as it is written (--include-partial-messages), a
/// note for each tool it uses, its questions and the end of each turn.
#[derive(Default)]
pub struct ChatStream {
    root: String,          // the project's folder: paths in tool notes are shown relative to it
    current: String,       // the message being streamed
    streamed: Vec<String>, // messages whose text came as deltas
    wrote: bool,           // text was added this turn: the next message starts a new paragraph
}

impl ChatStream {
    /// A stream for a conversation in root (tool notes name paths relative to it).
    pub fn new(root: &str) -> ChatStream {
        ChatStream { root: root.to_string(), ..Default::default() }
    }

    pub fn feed(&mut self, raw: &str) -> Vec<Action> {
        let Some(line) = json::parse(raw) else { return Vec::new() };
        let mut out = Vec::new();
        let kind = line.get("type").str().unwrap_or("");
        if let Some(id) = line.get("session_id").str().filter(|id| !id.is_empty()) {
            if kind == "system" || kind == "result" {
                out.push(Action::Session(id.to_string()));
            }
        }
        if line.get("parent_tool_use_id").str().is_some_and(|id| !id.is_empty()) {
            return out; // a subagent's own work
        }
        match kind {
            "system" if line.get("subtype").str() == Some("init") => {
                let commands: Vec<String> =
                    line.get("slash_commands").array().iter().filter_map(|c| c.str()).map(str::to_string).collect();
                if !commands.is_empty() {
                    out.push(Action::Commands(commands));
                }
            }
            "stream_event" => {
                let event = line.get("event");
                match event.get("type").str().unwrap_or("") {
                    "message_start" => {
                        self.current = event.get("message").get("id").str().unwrap_or("").to_string();
                        if self.wrote {
                            out.push(Action::Text("\n\n".into()));
                            self.wrote = false;
                        }
                    }
                    "content_block_start" => {
                        let block = event.get("content_block");
                        match block.get("type").str().unwrap_or("") {
                            "thinking" | "redacted_thinking" => out.push(Action::Busy("Claude is thinking…".into())),
                            "text" => out.push(Action::Busy("Claude is writing…".into())),
                            "tool_use" => out.push(Action::Busy(format!(
                                "Claude is using {}…",
                                block.get("name").str().unwrap_or("a tool")
                            ))),
                            _ => {}
                        }
                    }
                    "content_block_delta" if event.get("delta").get("type").str() == Some("text_delta") => {
                        if !self.streamed.contains(&self.current) {
                            self.streamed.push(self.current.clone());
                        }
                        let text = event.get("delta").get("text").str().unwrap_or("");
                        if !text.is_empty() {
                            self.wrote = true;
                            out.push(Action::Text(text.to_string()));
                        }
                    }
                    _ => {}
                }
            }
            "assistant" => {
                let message = line.get("message");
                let id = message.get("id").str().unwrap_or("").to_string();
                for block in message.get("content").array() {
                    match block.get("type").str() {
                        Some("text") if !self.streamed.contains(&id) => {
                            self.wrote = true;
                            out.push(Action::Text(block.get("text").str().unwrap_or("").to_string()));
                        }
                        Some("tool_use") => {
                            let name = block.get("name").str().unwrap_or("?");
                            out.push(Action::Note(tool_note(&self.root, name, block.get("input"))));
                            self.wrote = false;
                        }
                        _ => {}
                    }
                }
            }
            "control_request" if line.get("request").get("subtype").str() == Some("can_use_tool") => {
                let request = line.get("request");
                out.push(Action::Ask {
                    request: line.get("request_id").str().unwrap_or("").to_string(),
                    tool: request.get("tool_name").str().unwrap_or("?").to_string(),
                    input: request.get("input").clone(),
                    suggestions: lasting(request.get("permission_suggestions")),
                });
            }
            "result" => {
                self.wrote = false;
                let error = line
                    .get("is_error")
                    .is_true()
                    .then(|| line.get("result").str().or(line.get("subtype").str()).unwrap_or("failed").to_string());
                out.push(Action::Done { error, info: turn_info(&line) });
            }
            _ => {}
        }
        out
    }
}

/// What /help shows: the panel's own commands, then the ones Claude Code named.
pub fn help(commands: &[String]) -> String {
    let mut out = String::from(
        "\n\n**Commands**\n\n- `/clear`, `/new`: a new conversation\n- `/help`: this list\n\nThe rest go to Claude Code",
    );
    if commands.is_empty() {
        out += " (they show here after the first message).\n\n";
    } else {
        let names: Vec<String> = commands.iter().map(|c| format!("`/{}`", c.trim_start_matches('/'))).collect();
        out += &format!(": {}.\n\n", names.join(", "));
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn choice(mode: &str, model: &str, effort: &str) -> Choice {
        Choice { mode: mode.into(), model: model.into(), effort: effort.into() }
    }

    #[test]
    fn modes() {
        let ask = arguments(&Choice::default(), None);
        assert!(ask.windows(2).any(|w| w[0] == "--tools" && w[1].is_empty()));
        assert!(!ask.contains(&"--resume".to_string()));
        assert!(!ask.contains(&"--model".to_string()) && !ask.contains(&"--effort".to_string()));
        let read = arguments(&choice("Read", "Claude Opus 5.5", "Extra high"), Some("s1"));
        assert!(read.windows(2).any(|w| w[0] == "--tools" && w[1] == "Read,Grep,Glob"));
        assert!(read.windows(2).any(|w| w[0] == "--resume" && w[1] == "s1"));
        assert!(read.windows(2).any(|w| w[0] == "--model" && w[1] == "claude-opus-5-5"));
        assert!(read.windows(2).any(|w| w[0] == "--effort" && w[1] == "xhigh"));
        let edit = arguments(&choice("Edit", "Default model", "Low"), None);
        assert!(edit.windows(2).any(|w| w[0] == "--permission-mode" && w[1] == "acceptEdits"));
        assert!(!edit.contains(&"--tools".to_string()));
        assert!(edit.windows(2).any(|w| w[0] == "--permission-prompt-tool" && w[1] == "stdio"));
        let plan = arguments(&choice("Plan", "Claude Haiku 5.5", "Default effort"), None);
        assert!(plan.windows(2).any(|w| w[0] == "--permission-mode" && w[1] == "plan"));
        assert!(!plan.contains(&"--tools".to_string()));
    }

    #[test]
    fn choices_saved() {
        let c = choice("Plan", "Claude Sonnet 5.5", "High");
        assert_eq!(Choice::parse(&c.write()), c);
        assert_eq!(Choice::parse("mode=Odd\nmodel=gpt\nnonsense"), Choice::default());
        assert_eq!(flag(&MODELS, "Claude Fable 5.2"), "claude-fable-5-2");
        assert_eq!(flag(&EFFORTS, "nope"), "");
    }

    #[test]
    fn lines_written() {
        assert_eq!(user_message("hi \"you\""), r#"{"type":"user","message":{"role":"user","content":"hi \"you\""}}"#);
        let input = json::parse(r#"{"command":"ls -l"}"#).unwrap();
        let none = Json::Null;
        assert_eq!(
            permission("r1", Answer::Allow, &input, &none),
            r#"{"type":"control_response","response":{"subtype":"success","request_id":"r1","response":{"behavior":"allow","updatedInput":{"command":"ls -l"}}}}"#
        );
        assert!(permission("r1", Answer::Deny, &input, &none).contains(r#""behavior":"deny""#));
        let suggestions = json::parse(
            r#"[{"type":"addRules","rules":[{"toolName":"Bash","ruleContent":"ls:*"}],"behavior":"allow","destination":"localSettings"}]"#,
        )
        .unwrap();
        let always = permission("r1", Answer::Always, &input, &suggestions);
        assert!(always.contains(r#""updatedPermissions":[{"type":"addRules""#), "{always}");
        assert!(json::parse(&always).is_some());
        assert_eq!(choices(&suggestions), ["Allow", "Always allow", "Deny"]);
        assert_eq!(choices(&none), ["Allow", "Deny"]);
        assert_eq!(answer("Always allow"), Answer::Always);
        assert_eq!(
            question("Bash", &input, &suggestions),
            "Claude wants to use Bash:\nls -l\nAlways allow keeps: Bash(ls:*) in this project, for you"
        );
        let mode = json::parse(r#"[{"type":"setMode","mode":"acceptEdits","destination":"session"}]"#).unwrap();
        assert_eq!(always_text(&mode).as_deref(), Some("the acceptEdits mode"));
        assert_eq!(lasting(&mode), Json::Array(Vec::new()));
        assert_eq!(
            interrupt("stop1"),
            r#"{"type":"control_request","request_id":"stop1","request":{"subtype":"interrupt"}}"#
        );
        assert_eq!(user_block("a\nb", &Choice::default(), &[]), "\n\n---\n\n**You** · Ask\n\n> a\n> b\n\n");
        assert_eq!(
            user_block("a", &choice("Read", "Claude Opus 5.5", "High"), &[]),
            "\n\n---\n\n**You** · Read · Claude Opus 5.5 · High effort\n\n> a\n\n"
        );
        // a model saved under its old name is read as its new one
        assert_eq!(Choice::parse("model=Opus\n").model, "Claude Opus 5.5");
        let picture = std::env::temp_dir().join(format!("t-code-chat-{}.png", std::process::id()));
        std::fs::write(&picture, b"\x89PNG").unwrap();
        let attached = [attach::Attachment { path: picture.to_string_lossy().into(), mime: "image/png".into() }];
        let line = user_message_with("look", &attached, "/nowhere");
        assert!(line.starts_with(
            r#"{"type":"user","message":{"role":"user","content":[{"type":"text","text":"look"},{"type":"image","#
        ));
        std::fs::remove_file(&picture).unwrap();
    }

    #[test]
    fn notes() {
        let edit = json::parse(r#"{"file_path":"/p/a.c","old_string":"int x;","new_string":"long x;\n```"}"#).unwrap();
        assert_eq!(tool_note("/p", "Edit", &edit), "\n\n`› Edit a.c`\n\n````diff\n-int x;\n+long x;\n+```\n````\n\n");
        let write = json::parse(r#"{"file_path":"/p/b.c","content":"a\nb"}"#).unwrap();
        assert_eq!(tool_note("/p", "Write", &write), "\n\n`› Write b.c`\n\n```diff\n+a\n+b\n```\n\n");
        let todo = json::parse(
            r#"{"todos":[{"content":"Read","status":"completed"},{"content":"Fix","activeForm":"Fixing","status":"in_progress"},{"content":"Test","status":"pending"}]}"#,
        )
        .unwrap();
        assert_eq!(
            tool_note("/p", "TodoWrite", &todo),
            "\n\n**To do**\n\n- [x] Read\n- [ ] **Fixing**\n- [ ] Test\n\n"
        );
        let bash = json::parse(r#"{"command":"ls `x`"}"#).unwrap();
        assert_eq!(tool_note("/p", "Bash", &bash), "\n\n`› Bash ls 'x'`\n\n");
        let long: String = (0..70).map(|i| format!("{i}\n")).collect();
        assert!(diff("", &long).ends_with("*… 10 more line(s)*\n"));
    }

    #[test]
    fn info() {
        let result = json::parse(
            r#"{"duration_ms":12345,"total_cost_usd":0.01234,"usage":{"input_tokens":12,"cache_read_input_tokens":15000,"cache_creation_input_tokens":200,"output_tokens":420}}"#,
        )
        .unwrap();
        assert_eq!(turn_info(&result), "12.3 s · 15.2k in · 420 out · $0.0123 at API prices");
        assert_eq!(turn_info(&Json::Null), "");
        assert!(help(&["compact".into(), "/review".into()]).contains("`/compact`, `/review`"));
    }

    #[test]
    fn stream() {
        let mut s = ChatStream::new("/p");
        let lines = [
            r#"{"type":"system","subtype":"init","session_id":"s1","slash_commands":["compact","review"]}"#,
            r#"{"type":"stream_event","event":{"type":"message_start","message":{"id":"m1"}}}"#,
            r#"{"type":"stream_event","event":{"type":"content_block_start","content_block":{"type":"thinking"}}}"#,
            r#"{"type":"stream_event","event":{"type":"content_block_start","content_block":{"type":"text"}}}"#,
            r#"{"type":"stream_event","event":{"type":"content_block_delta","delta":{"type":"text_delta","text":"Hel"}}}"#,
            r#"{"type":"stream_event","event":{"type":"content_block_delta","delta":{"type":"text_delta","text":"lo "}}}"#,
            r#"{"type":"assistant","message":{"id":"m1","content":[{"type":"text","text":"Hello "}]}}"#,
            r#"{"type":"stream_event","event":{"type":"content_block_start","content_block":{"type":"tool_use","name":"Bash"}}}"#,
            r#"{"type":"assistant","message":{"id":"m1","content":[{"type":"tool_use","name":"Bash","input":{"command":"ls `x`"}}]}}"#,
            r#"{"type":"control_request","request_id":"r1","request":{"subtype":"can_use_tool","tool_name":"Bash","input":{"command":"ls"},"permission_suggestions":[{"type":"setMode","mode":"acceptEdits"}]}}"#,
            r#"{"type":"stream_event","event":{"type":"message_start","message":{"id":"m2"}}}"#,
            r#"{"type":"assistant","message":{"id":"m2","content":[{"type":"tool_use","name":"Read","input":{"file_path":"/p/src/a.c"}}]}}"#,
            r#"{"type":"assistant","message":{"id":"m2","content":[{"type":"text","text":"Done."}]}}"#,
            r#"{"type":"assistant","message":{"id":"m3","content":[{"type":"text","text":"sub"}]},"parent_tool_use_id":"t1"}"#,
            r#"{"type":"result","subtype":"success","is_error":false,"result":"Done.","session_id":"s1","duration_ms":1000}"#,
            r#"{"type":"result","subtype":"error_during_execution","is_error":true,"session_id":"s1"}"#,
            "not json",
        ];
        let out: Vec<Action> = lines.iter().flat_map(|line| s.feed(line)).collect();
        assert_eq!(
            out,
            [
                Action::Session("s1".into()),
                Action::Commands(vec!["compact".into(), "review".into()]),
                Action::Busy("Claude is thinking…".into()),
                Action::Busy("Claude is writing…".into()),
                Action::Text("Hel".into()),
                Action::Text("lo ".into()),
                Action::Busy("Claude is using Bash…".into()),
                Action::Note("\n\n`› Bash ls 'x'`\n\n".into()),
                Action::Ask {
                    request: "r1".into(),
                    tool: "Bash".into(),
                    input: json::parse(r#"{"command":"ls"}"#).unwrap(),
                    suggestions: Json::Array(Vec::new()),
                },
                Action::Note("\n\n`› Read src/a.c`\n\n".into()),
                Action::Text("Done.".into()),
                Action::Session("s1".into()),
                Action::Done { error: None, info: "1.0 s".into() },
                Action::Session("s1".into()),
                Action::Done { error: Some("error_during_execution".into()), info: String::new() },
            ]
        );
    }

    #[test]
    fn attachment_blocks() {
        let dir = std::env::temp_dir().join(format!("t-code-chat-attach-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let root = dir.to_string_lossy().to_string();
        let (png, txt, bin) = (dir.join("a.png"), dir.join("b.txt"), dir.join("c.bin"));
        std::fs::write(&png, b"\x89PNG").unwrap();
        std::fs::write(&txt, "hello").unwrap();
        std::fs::write(&bin, b"\x00\x01").unwrap();
        let attached = [
            attach::Attachment { path: png.to_string_lossy().into(), mime: "image/png".into() },
            attach::Attachment { path: txt.to_string_lossy().into(), mime: "text/plain".into() },
            attach::Attachment { path: bin.to_string_lossy().into(), mime: "application/octet-stream".into() },
        ];
        let (blocks, named) = content_blocks(&attached, &root);
        assert_eq!(
            blocks[0],
            r#"{"type":"image","source":{"type":"base64","media_type":"image/png","data":"iVBORw=="}}"#
        );
        assert_eq!(blocks[1], r#"{"type":"text","text":"<file path=\"b.txt\">\nhello\n</file>"}"#);
        assert_eq!(named, vec!["c.bin".to_string()]);
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
