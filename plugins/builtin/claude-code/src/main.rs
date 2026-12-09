//! Claude Agent for t-code, in Rust (the standard library only): it runs Claude Code, Anthropic's own
//! claude command, which the user installs and signs in to themselves (their own Claude account or API
//! key, in a terminal). The plugin never reads, keeps or passes on any sign-in: it only starts claude.
//!
//! - `chat`: shows the "Claude Agent" panel on the right (its tab comes with the project): a
//!   conversation in Markdown, a box to write in and beside it the model, the effort and the mode (Ask:
//!   no tools; Read: reads files; Plan: plans, changing nothing; Edit: changes files). What claude wants
//!   to do that needs permission shows as a question with Allow (Always allow) and Deny.
//! - `new`: a new conversation in the panel.
//! - `send`: puts a reference to the selection ("@src/main.c#L5-10") into the chat's box.
//! - `ask`: puts a reference to the active file into the chat's box.
//! - `review`: has claude review the active buffer: its findings go to Problems (diagnostics) and
//!   to the "Claude Review" view at the bottom.
//! - `rewrite`: rewrites the selection as asked, as one undo step (`edit`), and selects the new text.
//! - `clear`: takes the review's diagnostics and its view away.
//! - `start` (with the project): adds the chat's tab, runs its conversations with claude, and
//!   opens the place ("src/main.c:42") a line of the review's view names when the line is activated.
//!
//! Review and rewrite use the model and effort last picked in the panel.

mod attach;
mod chat;
mod claude;
mod json;
mod tcode;

use chat::{Action, ChatStream, Choice};
use claude::Range;
use json::Json;
use std::io::{self, BufRead, BufReader, Read, Write};
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::process::{Child, ChildStdin, Command, Stdio};
use std::sync::{Arc, Mutex};
use tcode::{quote, Tcode};

const STATUS: &str = "claude";

const CHAT: &str = "chat"; // the panel's view id

fn env(name: &str) -> String {
    std::env::var(name).unwrap_or_default()
}

fn connect() -> io::Result<Tcode> {
    Tcode::connect(&env("TCODE_SOCKET"), &env("TCODE_PLUGIN_TOKEN"))
}

/// Whether e is t-code's "error <code> …" answer.
fn is_code(e: &io::Error, code: &str) -> bool {
    e.to_string().strip_prefix("error ").is_some_and(|rest| rest.split(' ').next() == Some(code))
}

/// The plugin works on, says things to and asks one t-code connection.
struct Plugin {
    t: Tcode,
    root: String,
}

impl Plugin {
    fn new() -> io::Result<Plugin> {
        let mut t = connect()?;
        let mut root = env("TCODE_PROJECT_ROOT");
        if root.is_empty() {
            root = t.request("get-project")?;
        }
        Ok(Plugin { t, root })
    }

    fn request(&mut self, command: &str, argument: &str) -> io::Result<String> {
        self.t.request(&format!("{command} {argument}"))
    }

    fn say(&mut self, text: &str) {
        let _ = self.request("say", &format!("Claude Agent: {text}"));
    }

    fn status(&mut self, text: &str) {
        let _ = self.request("status-set", &format!("{STATUS} Claude Agent: {text}"));
    }

    fn status_clear(&mut self) {
        let _ = self.request("status-clear", STATUS);
    }

    /// get-text or get-selection: "ok", then the text up to a NUL byte.
    fn text(&mut self, command: &str) -> io::Result<String> {
        self.t.request(command)?;
        self.t.until_nul()
    }

    /// The active editor's file; says so and answers None without one.
    fn active_file(&mut self) -> Option<String> {
        let file = self.request("get-file", "").unwrap_or_default();
        if file.is_empty() {
            self.say("open a file first");
            return None;
        }
        Some(file)
    }

    fn claude(&mut self) -> Option<PathBuf> {
        let found = claude::find_claude();
        if found.is_none() {
            self.say("it runs Claude Code, which is not installed: the Plugins window shows how (Needs)");
        }
        found
    }

    /// One line from the user; None when they closed the picker or typed nothing.
    fn question(&mut self, prompt: &str) -> io::Result<Option<String>> {
        match self.request("ask", prompt) {
            Ok(answer) if !answer.trim().is_empty() => Ok(Some(answer.trim().to_string())),
            Ok(_) => Ok(None),
            Err(e) if is_code(&e, "canceled") => Ok(None),
            Err(e) => Err(e),
        }
    }

    /// The selection's start and end (the cursor twice without one).
    fn selection_range(&mut self) -> io::Result<Range> {
        let answer = self.request("get-selection-range", "")?;
        let numbers: Vec<usize> = answer.split(' ').filter_map(|n| n.parse().ok()).collect();
        numbers.try_into().map_err(|_| io::Error::other(format!("odd get-selection-range answer {answer:?}")))
    }
}

/// Runs claude -p in root with the prompt on stdin and answers its outcome.
fn run_claude(claude: &Path, root: &str, prompt: &str, args: &[&str]) -> Result<claude::Outcome, String> {
    let mut child = Command::new(claude)
        .args(["-p", "--output-format", "stream-json", "--verbose"])
        .args(args)
        .args(saved_choice().model_arguments())
        .current_dir(root)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("claude did not start: {e}"))?;
    let mut stdin = child.stdin.take().unwrap();
    let stdout = child.stdout.take().unwrap();
    let mut stderr = child.stderr.take().unwrap();
    let prompt = prompt.to_string();
    std::thread::spawn(move || {
        let _ = stdin.write_all(prompt.as_bytes());
    });
    let errors = std::thread::spawn(move || {
        let mut text = String::new();
        let _ = io::Read::read_to_string(&mut stderr, &mut text);
        text
    });
    let mut stream = claude::Stream::default();
    for raw in BufReader::new(stdout).lines() {
        let Ok(raw) = raw else { break };
        stream.feed(&raw);
    }
    let status = child.wait();
    let errors = errors.join().unwrap_or_default();
    match stream.outcome {
        Some(outcome) if outcome.is_error => Err(format!("Claude Code: {}", first_line(&outcome.text))),
        Some(outcome) => Ok(outcome),
        None => {
            let mut message = errors.trim().lines().last().unwrap_or("").to_string();
            if message.is_empty() {
                message = format!("{:?}", status);
            }
            Err(format!("Claude Code gave no answer: {message} (is it signed in? run claude in a terminal)"))
        }
    }
}

fn first_line(text: &str) -> &str {
    text.trim().lines().next().unwrap_or("")
}

fn review() -> io::Result<()> {
    let mut p = Plugin::new()?;
    let Some(file) = p.active_file() else { return Ok(()) };
    let Some(claude) = p.claude() else { return Ok(()) };
    let text = p.text("get-text")?;
    let rel = claude::relative(&p.root, &file);
    let name = Path::new(&file).file_name().unwrap_or_default().to_string_lossy().into_owned();
    p.status(&format!("reviewing {name}…"));
    let prompt = format!(
        "Review this file for real problems: bugs, crashes, leaks, races, security holes, wrong edge cases. \
         Skip style and taste. Give each problem's line numbers (as numbered below), a severity (error: \
         certainly wrong, warning: likely wrong, info: worth a look) and one short sentence. No problems: an \
         empty list.\n\nFile: {rel}\n\n{}",
        claude::numbered(&text)
    );
    let root = p.root.clone();
    let result = run_claude(&claude, &root, &prompt, &["--tools", "", "--json-schema", claude::REVIEW_SCHEMA]);
    p.status_clear();
    let issues = match result.and_then(|outcome| claude::parse_review(&outcome.structured, &outcome.text)) {
        Ok(issues) => issues,
        Err(message) => {
            p.say(&message);
            return Ok(());
        }
    };
    p.request("diagnostics-set", &claude::diagnostics(&file, &issues))?;
    let mut lines = vec![format!("Review of {rel}: {} finding(s)", issues.len())];
    lines.extend(issues.iter().map(|i| format!("{rel}:{}: {}: {}", i.line, i.severity, i.message)));
    let view = format!(
        r#"{{"id":"review","title":"Claude Agent Review","where":"bottom","text":{}}}"#,
        quote(&lines.join("\n"))
    );
    p.request("view-open", &view)?;
    p.say(&format!("{} finding(s) in Problems", issues.len()));
    Ok(())
}

fn rewrite() -> io::Result<()> {
    let mut p = Plugin::new()?;
    let Some(file) = p.active_file() else { return Ok(()) };
    let Some(claude) = p.claude() else { return Ok(()) };
    let range = p.selection_range()?;
    let [l1, c1, l2, c2] = range;
    if l1 == l2 && c1 == c2 {
        p.say("select the text to rewrite first");
        return Ok(());
    }
    let selection = p.text("get-selection")?;
    let before = p.text("get-text")?;
    let Some(how) = p.question("Rewrite the selection how?")? else { return Ok(()) };
    p.status("rewriting…");
    let mut prompt = format!(
        "Rewrite an excerpt of {} (lines {l1}-{l2}) as asked: {how}\n\nAnswer the new text of the excerpt alone \
         in \"text\": the same indentation, no Markdown fences, nothing around it.\n\nThe excerpt:\n```\n{selection}\n```\n",
        claude::relative(&p.root, &file)
    );
    if before.len() < 200 * 1024 {
        prompt += &format!("\nThe whole file, for context:\n```\n{before}\n```\n");
    }
    let root = p.root.clone();
    let result = run_claude(&claude, &root, &prompt, &["--tools", "", "--json-schema", claude::REWRITE_SCHEMA]);
    p.status_clear();
    let text = match result.and_then(|outcome| claude::parse_rewrite(&outcome.structured)) {
        Ok(text) => text,
        Err(message) => {
            p.say(&message);
            return Ok(());
        }
    };
    // The answer is for that text: not when another tab is active now or the text changed.
    if p.request("get-file", "").unwrap_or_default() != file {
        p.say(&format!("{} is no longer the active tab: nothing changed", claude::relative(&p.root, &file)));
        return Ok(());
    }
    if p.text("get-text")? != before {
        p.say("the file changed meanwhile: nothing changed");
        return Ok(());
    }
    p.request("edit", &format!(r#"[{{"range":[{l1},{c1},{l2},{c2}],"text":{}}}]"#, quote(&text)))?;
    let (line, column) = claude::end_of(l1, c1, &text);
    let _ = p.request("set-selection", &format!("{l1} {c1} {line} {column}"));
    p.say("rewritten (Ctrl+Z undoes it)");
    Ok(())
}

fn clear() -> io::Result<()> {
    let mut p = Plugin::new()?;
    let _ = p.request("diagnostics-clear", "");
    if let Err(e) = p.request("view-close", "review") {
        if !is_code(&e, "no-view") {
            return Err(e);
        }
    }
    p.say("review cleared");
    Ok(())
}

// The chat -------------------------------------------------------------------------------------

/// Where the panel's last mode, model and effort are kept between runs.
fn choice_file() -> PathBuf {
    let state = std::env::var_os("XDG_STATE_HOME")
        .filter(|v| !v.is_empty())
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from(env("HOME")).join(".local/state"));
    state.join("t-code-claude-code").join("choice")
}

fn saved_choice() -> Choice {
    Choice::parse(&std::fs::read_to_string(choice_file()).unwrap_or_default())
}

fn save_choice(choice: &Choice) {
    let file = choice_file();
    if let Some(dir) = file.parent() {
        let _ = std::fs::create_dir_all(dir);
    }
    let _ = std::fs::write(file, choice.write());
}

/// One menu item with its icon and the line under its name (tapi_1_3).
fn item(value: &str, icon: &str, detail: &str) -> String {
    format!(r#"{{"value":{},"icon":{},"detail":{}}}"#, quote(value), quote(icon), quote(detail))
}

/// One menu of view-open's "selects": the labels of table with their icons and details (icon for those
/// without one of their own), value picked.
fn select(id: &str, label: &str, icon: &str, items: &[(&str, &str, &str)], value: &str) -> String {
    let items: Vec<String> = items.iter().map(|(v, i, d)| item(v, i, d)).collect();
    format!(
        r#"{{"id":{},"label":{},"icon":{},"items":[{}],"value":{}}}"#,
        quote(id),
        quote(label),
        quote(icon),
        items.join(","),
        quote(value)
    )
}

/// The chat's panel with the welcome text, a new conversation's: its tab added beside the others, or
/// also switched to (show). Its menus start at the choice saved last.
fn new_chat(p: &mut Plugin, show: bool) -> io::Result<()> {
    let choice = saved_choice();
    let modes: Vec<String> =
        chat::MODES.iter().zip(chat::MODE_LOOKS).map(|(m, (icon, detail))| item(m, icon, detail)).collect();
    let models: Vec<(&str, &str, &str)> =
        chat::MODELS.iter().zip(chat::MODEL_DETAILS).map(|((l, _), d)| (*l, "", d)).collect();
    let efforts: Vec<(&str, &str, &str)> =
        chat::EFFORTS.iter().zip(chat::EFFORT_LOOKS).map(|((l, _), (i, d))| (*l, i, d)).collect();
    let view = format!(
        r#"{{"id":"{CHAT}","title":"Claude Agent","where":"right","icon":"tcode-chat-symbolic","markdown":true,"input":"Ask Claude…","attach":true,"selects":[{},{}],"modes":[{}],"mode":{},"text":{},"show":{show}}}"#,
        select("model", "Model", "tcode-model-symbolic", &models, &choice.model),
        select("effort", "Effort", "tcode-effort-symbolic", &efforts, &choice.effort),
        modes.join(","),
        quote(&choice.mode),
        quote(chat::WELCOME)
    );
    p.request("view-open", &view).map(|_| ())
}

/// Shows the chat's panel, opening it when it is not open (the start program opens it with the project).
fn open_chat(p: &mut Plugin) -> io::Result<()> {
    match p.request("view-show", CHAT) {
        Ok(_) => Ok(()),
        Err(e) if is_code(&e, "no-view") => new_chat(p, true),
        Err(e) => Err(e),
    }
}

fn chat_command() -> io::Result<()> {
    let mut p = Plugin::new()?;
    open_chat(&mut p)
}

/// Where the start program listens for the commands that change its conversation (`new`).
fn control_path() -> String {
    format!("{}.claude-code", env("TCODE_SOCKET"))
}

/// New Chat: the start program, which holds the conversation, starts a new one.
fn new_command() -> io::Result<()> {
    let mut p = Plugin::new()?;
    match UnixStream::connect(control_path()) {
        Ok(mut stream) => stream.write_all(b"new"),
        Err(_) => {
            open_chat(&mut p)?;
            p.say("the chat runs with a project: open a project folder first");
            Ok(())
        }
    }
}

/// The chat's box gets a reference to the active file: its selected lines (selection) or the file.
fn mention_in_chat(selection: bool) -> io::Result<()> {
    let mut p = Plugin::new()?;
    let Some(file) = p.active_file() else { return Ok(()) };
    let range = if selection { p.selection_range()? } else { [1, 1, 1, 1] };
    let mention = claude::mention(&p.root, &file, range);
    open_chat(&mut p)?;
    p.request("view-input", &format!("{CHAT} {mention} ")).map(|_| ())
}

/// One of claude's open permission questions.
struct Ask {
    request: String,
    input: Json,
    suggestions: Json,
}

/// The chat's conversation with claude, shared by the event loop and the threads reading claude.
#[derive(Default)]
struct Session {
    child: Option<Child>,
    stdin: Option<ChildStdin>,
    running: Option<Choice>, // what claude runs with
    choice: Choice,          // the panel's menus, as last heard
    id: Option<String>,      // claude's session, resumed when claude starts again
    busy: bool,              // a turn runs
    stopping: bool,          // Stop asked claude to end the turn
    stops: u64,              // interrupt requests sent (their ids)
    asks: Vec<Ask>,          // claude's open permission questions
    generation: u64,         // the claude run the reading thread belongs to
    signed_in: bool,         // claude auth status said so
    answer: String,          // the running turn's answer, so far
    answers: Vec<String>,    // the conversation's answers, for Copy answer
    commands: Vec<String>,   // the slash commands claude named
}

type Shared = Arc<Mutex<Session>>;

fn extend(t: &mut Tcode, text: &str) {
    let _ = t.request(&format!("view-extend {CHAT} {text}"));
}

/// Takes the questions in asks away from the panel.
fn drop_prompts(t: &mut Tcode, asks: Vec<Ask>) {
    for ask in asks {
        let _ = t.request(&format!(r#"view-prompt {{"id":"{CHAT}","prompt":{},"choices":[]}}"#, quote(&ask.request)));
    }
}

/// Whether claude is signed in (claude auth status); asked until it is. A claude without that
/// command is taken as signed in: it says so itself when it is not.
fn signed_in(shared: &Shared, claude: &Path) -> bool {
    if shared.lock().unwrap().signed_in {
        return true;
    }
    let yes = match Command::new(claude).args(["auth", "status"]).stdin(Stdio::null()).stderr(Stdio::null()).output() {
        Ok(out) => json::parse(&String::from_utf8_lossy(&out.stdout))
            .map(|status| status.get("loggedIn").is_true())
            .unwrap_or(!out.status.success() || out.stdout.is_empty()),
        Err(_) => true,
    };
    shared.lock().unwrap().signed_in = yes;
    yes
}

const NOT_INSTALLED: &str = "**Claude Code is not installed.** Claude Agent runs Claude Code, Anthropic's own \
program: install it (the Plugins window shows how, under Needs), sign in to it in a terminal with your own Claude \
account or Anthropic API key (run `claude`, then `/login`), and ask again.";

const NOT_SIGNED_IN: &str = "**Claude Code is not signed in.** Claude Agent runs Claude Code, which you sign in to \
yourself, with your own Claude account (Pro, Max, Team or Enterprise) or Anthropic API key: run `claude` in a \
terminal and sign in (`/login`), or run `claude auth login`. Then ask again. t-code never sees your sign-in.";

/// Where the user is: the active file and its cursor or selection, after the message.
fn chat_context(p: &mut Plugin) -> String {
    let file = p.request("get-file", "").unwrap_or_default();
    if file.is_empty() {
        return String::new();
    }
    let rel = claude::relative(&p.root, &file);
    match p.selection_range() {
        Ok([l1, c1, l2, c2]) if l1 == l2 && c1 == c2 => {
            format!("\n\n(Open in the editor: {rel}, the cursor on line {l1}.)")
        }
        Ok([l1, _, l2, _]) => format!("\n\n(Open in the editor: {rel}, lines {l1}-{l2} selected.)"),
        Err(_) => format!("\n\n(Open in the editor: {rel}.)"),
    }
}

/// A new conversation: claude ends, the next message starts it without resuming, and the panel shows
/// the welcome text again.
fn new_conversation(t: &mut Tcode, shared: &Shared) {
    kill_claude(Some(t), shared);
    {
        let mut s = shared.lock().unwrap();
        s.id = None;
        s.answers.clear();
    }
    let _ = t.request(&format!("view-set {CHAT} {}", chat::WELCOME));
}

/// The user sent text with choice: it goes to claude, started (again) with that choice when it does
/// not run with it, resuming the conversation. /clear, /new and /help are the panel's own; other
/// slash commands go to claude as they are.
fn chat_input(
    p: &mut Plugin,
    shared: &Shared,
    text: &str,
    choice: Choice,
    attached: &[attach::Attachment],
) -> io::Result<()> {
    save_choice(&choice);
    shared.lock().unwrap().choice = choice.clone();
    match text {
        "/clear" | "/new" => {
            new_conversation(&mut p.t, shared);
            return Ok(());
        }
        "/help" => {
            let help = chat::help(&shared.lock().unwrap().commands);
            extend(&mut p.t, &help);
            return Ok(());
        }
        _ => {}
    }
    if shared.lock().unwrap().busy {
        extend(&mut p.t, "\n\n*Claude is still answering: wait for it, or press Stop.*\n\n");
        return Ok(());
    }
    extend(&mut p.t, &chat::user_block(text, &choice, attached));
    let Some(claude) = claude::find_claude() else {
        extend(&mut p.t, NOT_INSTALLED);
        return Ok(());
    };
    if !signed_in(shared, &claude) {
        extend(&mut p.t, NOT_SIGNED_IN);
        return Ok(());
    }
    // Ask reads no files; a slash command goes as it is
    let context = if text.starts_with('/') || choice.mode == "Ask" { String::new() } else { chat_context(p) };
    let attached = if text.starts_with('/') { &[][..] } else { attached };
    let message = chat::user_message_with(&format!("{text}{context}"), attached, &p.root);
    let mut s = shared.lock().unwrap();
    let alive = s.child.as_mut().is_some_and(|c| c.try_wait().ok().flatten().is_none());
    if !alive || s.running.as_ref() != Some(&choice) {
        if let Some(mut child) = s.child.take() {
            let _ = child.kill();
            let _ = child.wait();
        }
        s.stdin = None;
        s.generation += 1;
        let spawned = Command::new(&claude)
            .args(chat::arguments(&choice, s.id.as_deref()))
            .current_dir(&p.root)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn();
        let mut child = match spawned {
            Ok(child) => child,
            Err(e) => {
                drop(s);
                extend(&mut p.t, &format!("**Claude Code did not start:** {e}"));
                return Ok(());
            }
        };
        let (stdout, stderr) = (child.stdout.take().unwrap(), child.stderr.take().unwrap());
        s.stdin = child.stdin.take();
        s.child = Some(child);
        s.running = Some(choice);
        let (reader, generation, root) = (shared.clone(), s.generation, p.root.clone());
        std::thread::spawn(move || read_claude(reader, generation, root, stdout, stderr));
    }
    let written = match s.stdin.as_mut() {
        Some(w) => writeln!(w, "{message}").and_then(|_| w.flush()),
        None => Err(io::Error::other("claude's input is closed")),
    };
    s.busy = written.is_ok();
    s.stopping = false;
    s.answer.clear();
    drop(s);
    match written {
        Ok(()) => p.request("view-busy", &format!("{CHAT} Claude is working…")).map(|_| ()),
        Err(e) => {
            extend(&mut p.t, &format!("**Claude Code did not take the message:** {e}"));
            Ok(())
        }
    }
}

/// The end of a turn in the transcript: stopped or claude's error, then its time, tokens and price
/// and a link that copies the answer (answer: its number, None without text).
fn turn_end(stopped: bool, error: Option<String>, info: &str, answer: Option<usize>) -> String {
    let mut out = String::from("\n\n");
    if stopped {
        out += "*Stopped.*\n\n";
    } else if let Some(error) = error {
        out += &format!("**Claude Code:** {error}\n\n");
    }
    let mut line = Vec::new();
    if !info.is_empty() {
        line.push(format!("*{info}*"));
    }
    if let Some(n) = answer {
        line.push(format!("[Copy answer](view:copy/{n} \"Copy this answer as Markdown\")"));
    }
    if !line.is_empty() {
        out += &line.join(" · ");
        out += "\n\n";
    }
    out
}

/// Reads one claude run's output into the panel until it ends (a connection of its own).
fn read_claude(
    shared: Shared,
    generation: u64,
    root: String,
    stdout: std::process::ChildStdout,
    mut stderr: std::process::ChildStderr,
) {
    let errors = std::thread::spawn(move || {
        let mut text = String::new();
        let _ = io::Read::read_to_string(&mut stderr, &mut text);
        text
    });
    let Ok(mut t) = connect() else { return };
    let mut stream = ChatStream::new(&root);
    let mut busy_text = String::new();
    for raw in BufReader::new(stdout).lines() {
        let Ok(raw) = raw else { break };
        for action in stream.feed(&raw) {
            match action {
                Action::Text(text) => {
                    shared.lock().unwrap().answer.push_str(&text);
                    extend(&mut t, &text);
                }
                Action::Note(text) => extend(&mut t, &text),
                Action::Busy(text) => {
                    let s = shared.lock().unwrap();
                    if s.busy && !s.stopping && text != busy_text {
                        drop(s);
                        let _ = t.request(&format!("view-busy {CHAT} {text}"));
                        busy_text = text;
                    }
                }
                Action::Session(id) => shared.lock().unwrap().id = Some(id),
                Action::Commands(commands) => shared.lock().unwrap().commands = commands,
                Action::Ask { request, tool, input, suggestions } => {
                    let question = chat::question(&tool, &input, &suggestions);
                    let choices: Vec<String> = chat::choices(&suggestions).iter().map(|c| quote(c)).collect();
                    shared.lock().unwrap().asks.push(Ask { request: request.clone(), input, suggestions });
                    let _ = t.request(&format!(
                        r#"view-prompt {{"id":"{CHAT}","prompt":{},"text":{},"choices":[{}]}}"#,
                        quote(&request),
                        quote(&question),
                        choices.join(",")
                    ));
                }
                Action::Done { error, info } => {
                    let mut s = shared.lock().unwrap();
                    s.busy = false;
                    let stopped = std::mem::take(&mut s.stopping);
                    let asks = std::mem::take(&mut s.asks);
                    let answer = std::mem::take(&mut s.answer).trim().to_string();
                    let number = (!answer.is_empty()).then(|| {
                        s.answers.push(answer);
                        s.answers.len()
                    });
                    drop(s);
                    busy_text.clear();
                    drop_prompts(&mut t, asks);
                    let _ = t.request(&format!("view-busy {CHAT}"));
                    extend(&mut t, &turn_end(stopped, error, &info, number));
                }
            }
        }
    }
    let errors = errors.join().unwrap_or_default();
    let mut s = shared.lock().unwrap();
    if s.generation != generation {
        return; // stopped, or started again with another choice
    }
    let was_busy = std::mem::take(&mut s.busy);
    let asks = std::mem::take(&mut s.asks);
    s.stdin = None;
    s.running = None;
    if let Some(mut child) = s.child.take() {
        let _ = child.wait();
    }
    drop(s);
    drop_prompts(&mut t, asks);
    if was_busy {
        let _ = t.request(&format!("view-busy {CHAT}"));
        let why = errors.trim().lines().last().unwrap_or("it ended without an answer").to_string();
        extend(&mut t, &format!("\n\n**Claude Code stopped:** {why}\n\n"));
    }
}

/// One of claude's permission questions was answered.
fn chat_choice(shared: &Shared, prompt: &str, choice: &str) {
    let mut s = shared.lock().unwrap();
    let Some(at) = s.asks.iter().position(|ask| ask.request == prompt) else { return };
    let ask = s.asks.remove(at);
    let line = chat::permission(&ask.request, chat::answer(choice), &ask.input, &ask.suggestions);
    if let Some(w) = s.stdin.as_mut() {
        let _ = writeln!(w, "{line}").and_then(|_| w.flush());
    }
}

/// claude ends now (t-code closes, a new conversation, or it did not stop when asked); the next
/// message starts it again, resuming the conversation.
fn kill_claude(t: Option<&mut Tcode>, shared: &Shared) {
    let mut s = shared.lock().unwrap();
    s.generation += 1;
    if let Some(mut child) = s.child.take() {
        let _ = child.kill();
        let _ = child.wait();
    }
    s.stdin = None;
    s.running = None;
    s.stopping = false;
    s.answer.clear();
    let was_busy = std::mem::take(&mut s.busy);
    let asks = std::mem::take(&mut s.asks);
    drop(s);
    let Some(t) = t else { return };
    drop_prompts(t, asks);
    let _ = t.request(&format!("view-busy {CHAT}"));
    if was_busy {
        extend(t, "\n\n*Stopped.*\n\n");
    }
}

/// Stop: claude is asked to end the turn (it stays, with the conversation); when it has not within
/// 5 seconds, it is ended.
fn chat_stop(t: &mut Tcode, shared: &Shared) {
    let mut s = shared.lock().unwrap();
    if !s.busy {
        drop(s);
        let _ = t.request(&format!("view-busy {CHAT}"));
        return;
    }
    s.stops += 1;
    let line = chat::interrupt(&format!("stop-{}", s.stops));
    s.stopping = true;
    let written = s.stdin.as_mut().is_some_and(|w| writeln!(w, "{line}").and_then(|_| w.flush()).is_ok());
    let generation = s.generation;
    drop(s);
    if !written {
        kill_claude(Some(t), shared);
        return;
    }
    let _ = t.request(&format!("view-busy {CHAT} Stopping…"));
    let shared = shared.clone();
    std::thread::spawn(move || {
        std::thread::sleep(std::time::Duration::from_secs(5));
        let stuck = {
            let s = shared.lock().unwrap();
            s.generation == generation && s.busy && s.stopping
        };
        if stuck {
            let mut t = connect().ok();
            kill_claude(t.as_mut(), &shared);
        }
    });
}

/// A "view:" link in the chat: copy/<n> copies that answer, new starts a new conversation.
fn chat_link(p: &mut Plugin, shared: &Shared, link: &str) -> io::Result<()> {
    if link == "new" {
        new_conversation(&mut p.t, shared);
        return Ok(());
    }
    let Some(n) = link.strip_prefix("copy/").and_then(|n| n.parse::<usize>().ok()) else { return Ok(()) };
    let answer = shared.lock().unwrap().answers.get(n.wrapping_sub(1)).cloned();
    if let Some(answer) = answer {
        p.request("copy", &answer)?;
        p.say("copied the answer");
    }
    Ok(())
}

/// A menu beside the box changed: it is kept for the next message, and for the next start.
fn chat_select(shared: &Shared, select: &str, value: &str) {
    let mut s = shared.lock().unwrap();
    match select {
        "model" if chat::MODELS.iter().any(|(l, _)| *l == value) => s.choice.model = value.into(),
        "effort" if chat::EFFORTS.iter().any(|(l, _)| *l == value) => s.choice.effort = value.into(),
        _ => return,
    }
    save_choice(&s.choice);
}

/// The choice a view_input event carries: its mode and its selects, what is missing from the panel's
/// last known choice.
fn input_choice(event: &Json, known: &Choice) -> Choice {
    let mut choice = known.clone();
    let pick = |value: Option<&str>, ok: &dyn Fn(&str) -> bool| value.filter(|v| ok(v)).map(str::to_string);
    if let Some(mode) = pick(event.get("mode").str(), &|v| chat::MODES.contains(&v)) {
        choice.mode = mode;
    }
    let selects = event.get("selects");
    if let Some(model) = pick(selects.get("model").str(), &|v| chat::MODELS.iter().any(|(l, _)| *l == v)) {
        choice.model = model;
    }
    if let Some(effort) = pick(selects.get("effort").str(), &|v| chat::EFFORTS.iter().any(|(l, _)| *l == v)) {
        choice.effort = effort;
    }
    choice
}

/// Takes the start program's commands (`new`) from the plugin's own commands, on a socket beside
/// t-code's.
fn listen(shared: Shared) {
    let path = control_path();
    let _ = std::fs::remove_file(&path); // the last project's
    let Ok(listener) = UnixListener::bind(&path) else { return };
    std::thread::spawn(move || {
        for stream in listener.incoming() {
            let Ok(stream) = stream else { continue };
            let mut word = String::new();
            let _ = stream.take(16).read_to_string(&mut word);
            if word.trim() == "new" {
                if let Ok(mut t) = connect() {
                    let _ = t.request(&format!("view-show {CHAT}"));
                    new_conversation(&mut t, &shared);
                }
            }
        }
    });
}

/// Runs the chat's conversations and opens the places the review's lines name when they are
/// activated. It ends when t-code closes the connection or stops it (SIGTERM ends the process;
/// claude then sees its input close).
fn start() -> io::Result<()> {
    let mut p = Plugin::new()?;
    let mut events = connect()?;
    events.request("subscribe")?;
    let me = env("TCODE_PLUGIN_ID");
    let shared: Shared = Arc::default();
    shared.lock().unwrap().choice = saved_choice();
    new_chat(&mut p, false)?; // the chat's tab is there with the project, a new conversation
    listen(shared.clone());
    let exists = |path: &Path| path.is_file();
    while let Some(line) = events.line()? {
        if tcode::member(&line, "plugin") != me {
            continue;
        }
        let chat = tcode::member(&line, "id") == CHAT;
        match tcode::member(&line, "event").as_str() {
            "view_activated" if !chat => {
                if let Some(place) = claude::locate(&p.root, &tcode::member(&line, "text"), exists) {
                    p.request("open", &place)?;
                }
            }
            "view_input" if chat => {
                let event = json::parse(&line).unwrap_or_default();
                let choice = input_choice(&event, &shared.lock().unwrap().choice);
                let attached = attach::from_event(&event);
                chat_input(&mut p, &shared, event.get("text").str().unwrap_or(""), choice, &attached)?
            }
            "view_select" if chat => {
                chat_select(&shared, &tcode::member(&line, "select"), &tcode::member(&line, "value"))
            }
            "view_link" if chat => chat_link(&mut p, &shared, &tcode::member(&line, "link"))?,
            "view_choice" if chat => {
                chat_choice(&shared, &tcode::member(&line, "prompt"), &tcode::member(&line, "choice"))
            }
            "view_stop" if chat => chat_stop(&mut p.t, &shared),
            _ => {}
        }
    }
    kill_claude(None, &shared);
    Ok(())
}

fn main() {
    let command = std::env::args().nth(1).unwrap_or_default();
    let result = match command.as_str() {
        "chat" => chat_command(),
        "new" => new_command(),
        "send" => mention_in_chat(true),
        "ask" => mention_in_chat(false),
        "review" => review(),
        "rewrite" => rewrite(),
        "clear" => clear(),
        "start" => start(),
        _ => {
            eprintln!("claude-code: unknown command {command:?}");
            std::process::exit(2);
        }
    };
    if let Err(e) = result {
        eprintln!("claude-code: {e}");
        std::process::exit(1);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn turn_ends() {
        assert_eq!(
            turn_end(false, None, "1.0 s", Some(2)),
            "\n\n*1.0 s* · [Copy answer](view:copy/2 \"Copy this answer as Markdown\")\n\n"
        );
        assert_eq!(turn_end(true, Some("x".into()), "", None), "\n\n*Stopped.*\n\n");
        assert_eq!(turn_end(false, Some("bad".into()), "", None), "\n\n**Claude Code:** bad\n\n");
    }

    #[test]
    fn input_choices() {
        let known = Choice { mode: "Read".into(), model: "Claude Opus 5.5".into(), effort: "High".into() };
        let event = json::parse(
            r#"{"event":"view_input","text":"hi","mode":"Plan","selects":{"model":"Claude Haiku 5.5","effort":"odd"}}"#,
        )
        .unwrap();
        assert_eq!(
            input_choice(&event, &known),
            Choice { mode: "Plan".into(), model: "Claude Haiku 5.5".into(), effort: "High".into() }
        );
    }
}
