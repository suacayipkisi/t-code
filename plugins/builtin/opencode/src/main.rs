//! A t-code plugin (tapi_1_3) that runs a coding agent over the Agent Client Protocol in a chat panel
//! on the right: agent.rs names which one. The agent runs as the user's own program, signed in by the
//! user; t-code only talks to it over its stdin and stdout.
//!
//! - `start` (with the project): opens the chat's panel and holds the conversation: the agent starts
//!   with the first message (or at once when its menus are not known yet), one session per
//!   conversation, its model, thinking level and mode picked from icons beside the box, files and
//!   pictures attached, permission questions as buttons.
//! - `chat`: shows the panel; `new`: a new conversation; `send` / `ask`: the selection or the file
//!   referenced in the box.

mod acp;
mod agent;
#[allow(dead_code)] // the same file in each agent plugin, not all of it used by each
mod attach;
mod json;
#[allow(dead_code)]
mod tcode;

use json::Json;
use std::collections::HashMap;
use std::io::{self, BufRead, BufReader, Read, Write};
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::process::{Child, ChildStderr, ChildStdin, ChildStdout, Command, Stdio};
use std::sync::{Arc, Mutex};
use std::time::Instant;
use tcode::{quote, Tcode};

const CHAT: &str = "chat"; // the panel's view id
const STDERR_KEPT: usize = 2000; // bytes of the agent's stderr kept for when it stops by itself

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

/// One t-code connection and the project it works in.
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
        let _ = self.request("say", &format!("{}: {text}", agent::NAME));
    }

    /// The selection's start and end (the cursor twice without one).
    fn selection_range(&mut self) -> io::Result<[usize; 4]> {
        let answer = self.request("get-selection-range", "")?;
        let numbers: Vec<usize> = answer.split(' ').filter_map(|n| n.parse().ok()).collect();
        numbers.try_into().map_err(|_| io::Error::other(format!("odd get-selection-range answer {answer:?}")))
    }
}

// What is kept between starts ---------------------------------------------------------------------

fn state_dir() -> PathBuf {
    let state = std::env::var_os("XDG_STATE_HOME")
        .filter(|v| !v.is_empty())
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from(env("HOME")).join(".local/state"));
    state.join(format!("t-code-{}", agent::ID))
}

/// The menus' last values, option id → the agent's value.
fn saved_choice() -> HashMap<String, String> {
    std::fs::read_to_string(state_dir().join("choice"))
        .unwrap_or_default()
        .lines()
        .filter_map(|l| l.split_once('=').map(|(k, v)| (k.to_string(), v.to_string())))
        .collect()
}

fn save_choice(choice: &HashMap<String, String>) {
    let mut lines: Vec<String> = choice.iter().map(|(k, v)| format!("{k}={v}\n")).collect();
    lines.sort();
    let _ = std::fs::create_dir_all(state_dir());
    let _ = std::fs::write(state_dir().join("choice"), lines.concat());
}

/// The session options the agent named last (its configOptions as JSON), for the menus before it runs.
fn cached_options() -> String {
    std::fs::read_to_string(state_dir().join("options")).unwrap_or_default()
}

fn cache_options(raw: &str) {
    let _ = std::fs::create_dir_all(state_dir());
    let _ = std::fs::write(state_dir().join("options"), raw);
}

/// The agent's program: on PATH, else in its usual places under the home folder.
fn find_program() -> Option<PathBuf> {
    use std::os::unix::fs::PermissionsExt;
    let executable = |p: &Path| p.metadata().is_ok_and(|m| m.is_file() && m.permissions().mode() & 0o111 != 0);
    let path = std::env::var_os("PATH").unwrap_or_default();
    if let Some(found) = std::env::split_paths(&path).map(|dir| dir.join(agent::PROGRAM)).find(|p| executable(p)) {
        return Some(found);
    }
    let home = PathBuf::from(std::env::var_os("HOME")?);
    agent::HOME_PLACES.iter().map(|place| home.join(place)).find(|p| executable(p))
}

// The conversation ----------------------------------------------------------------------------------

/// What one of the plugin's requests to the agent was.
enum Pending {
    Initialize,
    NewSession,
    SetOption,
    Prompt,
}

/// One of the agent's open permission questions: its name in the panel, its JSON-RPC id, its options.
struct Ask {
    prompt: String,
    id: String,
    options: Vec<(String, String)>,
}

/// The agent and the conversation, shared by the event loop and the threads reading the agent.
#[derive(Default)]
struct Session {
    child: Option<Child>,
    stdin: Option<ChildStdin>,
    generation: u64,                  // the agent run the reading threads belong to
    next_id: u64,                     // the last request id used
    pending: HashMap<u64, Pending>,   // the requests not answered yet
    session: Option<String>,          // the agent's session, once it made one
    pictures: bool,                   // the agent takes pictures in prompts
    options: Vec<acp::Option_>,       // the session options it offers
    shown_options: String,            // the options the panel's menus were made from (JSON)
    choice: HashMap<String, String>,  // the menus, option id → value
    applied: HashMap<String, String>, // what the session runs with
    waiting: usize,                   // option changes to be answered before the prompt goes
    queued: Option<Vec<String>>,      // the prompt's blocks, waiting for the session
    busy: bool,                       // a turn runs (or waits to start)
    stopping: bool,                   // Stop asked the agent to end the turn
    started: Option<Instant>,         // when the running turn went
    after_tool: bool,                 // the last thing shown was a tool's line
    answer: String,                   // the running turn's answer, so far
    answers: Vec<String>,             // the conversation's answers, for Copy answer
    plan: String,                     // the agent's latest plan this turn
    asks: Vec<Ask>,                   // open permission questions
    asked: u64,                       // permission questions so far (their names)
    commands: Vec<(String, String)>,  // the agent's slash commands
    stderr: String,                   // the end of the agent's stderr
    root: String,                     // the folder the agent runs in
}

type Shared = Arc<Mutex<Session>>;

impl Session {
    /// Writes a line to the agent; false when it is not running.
    fn send(&mut self, line: &str) -> bool {
        match self.stdin.as_mut() {
            Some(w) => writeln!(w, "{line}").and_then(|_| w.flush()).is_ok(),
            None => false,
        }
    }

    /// Sends a request made by build with the next id, remembered as what.
    fn call(&mut self, what: Pending, build: impl FnOnce(u64) -> String) -> bool {
        self.next_id += 1;
        let id = self.next_id;
        self.pending.insert(id, what);
        self.send(&build(id))
    }

    /// The options whose menu value differs from what the session runs with: set, counted as waited for.
    fn apply_choice(&mut self) {
        let Some(session) = self.session.clone() else { return };
        let changes: Vec<(String, String)> = self
            .options
            .iter()
            .filter_map(|o| {
                let want = self.choice.get(&o.id)?;
                let now = self.applied.get(&o.id).unwrap_or(&o.current);
                (want != now && o.name_of(want).is_some()).then(|| (o.id.clone(), want.clone()))
            })
            .collect();
        for (option, value) in changes {
            self.applied.insert(option.clone(), value.clone());
            if self.call(Pending::SetOption, |id| acp::set_option(id, &session, &option, &value)) {
                self.waiting += 1;
            }
        }
    }

    /// The queued prompt goes when the session is there and no option change is still unanswered.
    fn flush(&mut self) {
        let (Some(session), 0) = (self.session.clone(), self.waiting) else { return };
        let Some(blocks) = self.queued.take() else { return };
        self.started = Some(Instant::now());
        if !self.call(Pending::Prompt, |id| acp::prompt(id, &session, &blocks)) {
            self.busy = false;
        }
    }

    fn option_by_name(&self, name: &str) -> Option<&acp::Option_> {
        self.options.iter().find(|o| o.id == name)
    }
}

/// The panel's text as the plugin sent it, so the panel can be made again with it (new menus).
static TRANSCRIPT: Mutex<String> = Mutex::new(String::new());

fn extend(t: &mut Tcode, text: &str) {
    let mut all = TRANSCRIPT.lock().unwrap();
    all.push_str(text);
    let _ = t.request(&format!("view-extend {CHAT} {text}"));
}

/// The panel's text replaced (a new conversation's welcome).
fn set_text(t: &mut Tcode, text: &str) {
    let mut all = TRANSCRIPT.lock().unwrap();
    *all = text.to_string();
    let _ = t.request(&format!("view-set {CHAT} {text}"));
}

/// The busy line's text as last set, so the same text is not sent again with each streamed piece.
static BUSY: Mutex<String> = Mutex::new(String::new());

fn busy_line(t: &mut Tcode, text: &str) {
    let mut last = BUSY.lock().unwrap();
    if *last != text {
        *last = text.to_string();
        let _ = t.request(format!("view-busy {CHAT} {text}").trim_end());
    }
}

fn working() -> String {
    format!("{} is working…", agent::SHORT)
}

/// view-open for the chat with the options' menus (none when they are not known), at choice.
fn chat_view(options: &[acp::Option_], choice: &HashMap<String, String>, show: bool, text: &str) -> String {
    let (selects, modes) = acp::menus(options, &|id| choice.get(id).cloned());
    let modes = match modes {
        Some((items, picked)) => format!(r#","modes":[{}],"mode":{}"#, items.join(","), quote(&picked)),
        None => String::new(),
    };
    format!(
        r#"{{"id":"{CHAT}","title":{},"where":"right","icon":"tcode-chat-symbolic","markdown":true,"input":{},"attach":true,"selects":[{}]{modes},"text":{},"show":{show}}}"#,
        quote(agent::NAME),
        quote(agent::INPUT),
        selects.join(","),
        quote(text)
    )
}

/// The panel made again with its text when the agent's options differ from its menus (a view's menus
/// are made with it); while a turn runs, at its end.
fn rebuild_menus(t: &mut Tcode, shared: &Shared) {
    let mut s = shared.lock().unwrap();
    let raw = options_json(&s.options);
    if raw == s.shown_options || s.busy {
        return;
    }
    s.shown_options = raw;
    let all = TRANSCRIPT.lock().unwrap();
    let text = if all.is_empty() { agent::WELCOME.to_string() } else { all.clone() };
    let view = chat_view(&s.options, &s.choice, true, &text);
    let shown = t.request(&format!("view-show {CHAT}")).is_ok();
    let _ = t.request(&format!("view-close {CHAT}"));
    let view = if shown { view } else { view.replace(r#","show":true}"#, r#","show":false}"#) };
    let _ = t.request(&format!("view-open {view}"));
}

/// The options as the JSON they came in, near enough to tell a change.
fn options_json(options: &[acp::Option_]) -> String {
    options
        .iter()
        .map(|o| format!("{}:{}", o.id, o.values.iter().map(|v| v.name.as_str()).collect::<Vec<_>>().join("|")))
        .collect::<Vec<_>>()
        .join(";")
}

/// Starts the agent in root (and its session, through the reading thread); false when it is not there.
fn start_agent(shared: &Shared, root: &str) -> Result<(), String> {
    let program = find_program().ok_or_else(|| agent::NOT_INSTALLED.to_string())?;
    let mut child = Command::new(program)
        .args(agent::ARGS)
        .current_dir(root)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("\n\n**{} did not start:** {e}\n\n", agent::PROGRAM))?;
    let (stdout, stderr) = (child.stdout.take().unwrap(), child.stderr.take().unwrap());
    let mut s = shared.lock().unwrap();
    s.generation += 1;
    s.stdin = child.stdin.take();
    s.child = Some(child);
    s.session = None;
    s.pending.clear();
    s.applied.clear();
    s.waiting = 0;
    s.stderr.clear();
    s.root = root.to_string();
    s.call(Pending::Initialize, acp::initialize);
    let (generation, root) = (s.generation, root.to_string());
    let (reader, errors) = (shared.clone(), shared.clone());
    std::thread::spawn(move || read_agent(reader, generation, root, stdout));
    std::thread::spawn(move || read_stderr(errors, generation, stderr));
    Ok(())
}

fn stop_agent(shared: &Shared) {
    let mut s = shared.lock().unwrap();
    s.generation += 1;
    s.stdin = None;
    if let Some(mut child) = s.child.take() {
        let _ = child.kill();
        let _ = child.wait();
    }
    s.session = None;
    s.busy = false;
}

fn read_stderr(shared: Shared, generation: u64, stderr: ChildStderr) {
    for line in BufReader::new(stderr).lines().map_while(Result::ok) {
        let mut s = shared.lock().unwrap();
        if s.generation != generation {
            return;
        }
        s.stderr += &line;
        s.stderr.push('\n');
        if s.stderr.len() > STDERR_KEPT {
            let cut = s.stderr.len() - STDERR_KEPT;
            let cut = (cut..s.stderr.len()).find(|&i| s.stderr.is_char_boundary(i)).unwrap_or(0);
            s.stderr.drain(..cut);
        }
    }
}

/// Whether an error answer means the agent wants a sign-in.
fn is_auth_error(error: &Json) -> bool {
    let message = error.get("message").str().unwrap_or("").to_lowercase();
    error.get("code").number() == Some(-32000.0)
        || ["auth", "sign in", "log in", "login", "credential", "api key"].iter().any(|w| message.contains(w))
}

fn error_text(error: &Json) -> String {
    if is_auth_error(error) {
        return agent::NOT_SIGNED_IN.to_string();
    }
    format!("\n\n**{}:** {}\n\n", agent::SHORT, error.get("message").str().unwrap_or("an error").replace('\n', " "))
}

/// The end of a turn: its plan, how long it took and its Copy link, or why it ended early.
fn turn_end(reason: &str, plan: &str, seconds: f64, answer: Option<usize>) -> String {
    let mut out = String::new();
    if !plan.is_empty() {
        out += &format!("\n\n**Plan**\n\n{plan}");
    }
    let note = match reason {
        "cancelled" => "*Stopped.*".to_string(),
        "max_tokens" | "max_turn_requests" => format!("*{seconds:.1} s* · *the answer reached its length limit*"),
        "refusal" => format!("*{} declined to answer.*", agent::SHORT),
        _ => format!("*{seconds:.1} s*"),
    };
    out += &format!("\n\n{note}");
    if let (Some(n), false) = (answer, reason == "cancelled") {
        out += &format!(" · [Copy answer](view:copy/{n} \"Copy this answer as Markdown\")");
    }
    out + "\n\n"
}

/// Reads the agent's lines: answers to the plugin's requests, its requests (permission questions) and
/// its session updates, shown in the panel over a connection of its own.
fn read_agent(shared: Shared, generation: u64, root: String, stdout: ChildStdout) {
    let Ok(mut t) = connect() else { return };
    for line in BufReader::new(stdout).lines().map_while(Result::ok) {
        if shared.lock().unwrap().generation != generation {
            return;
        }
        let Some(message) = json::parse(&line) else { continue };
        match (message.get("method").str(), message.get("id")) {
            (Some(method), Json::Null) => {
                if method == "session/update" {
                    show_update(&mut t, &shared, message.get("params").get("update"), &root);
                }
            }
            (Some(method), id) => agent_request(&mut t, &shared, method, &id.write(), message.get("params"), &root),
            (None, id) => {
                let Some(id) = id.number() else { continue };
                answered(&mut t, &shared, id as u64, &message);
            }
        }
    }
    // the agent ended
    let (busy, stderr) = {
        let mut s = shared.lock().unwrap();
        if s.generation != generation {
            return;
        }
        let busy = s.busy || s.queued.is_some();
        s.stdin = None;
        if let Some(mut child) = s.child.take() {
            let _ = child.wait();
        }
        s.session = None;
        s.busy = false;
        s.queued = None;
        s.asks.clear();
        (busy, s.stderr.trim().to_string())
    };
    busy_line(&mut t, "");
    if busy {
        let detail = if stderr.is_empty() { String::new() } else { format!("\n\n```\n{stderr}\n```") };
        extend(&mut t, &format!("\n\n**{} stopped.**{detail}\n\n", agent::PROGRAM));
    }
}

/// One of the agent's requests: a permission question becomes buttons above the box; t-code does not take
/// the others (it said so in initialize).
fn agent_request(t: &mut Tcode, shared: &Shared, method: &str, id: &str, params: &Json, root: &str) {
    if method != "session/request_permission" {
        shared.lock().unwrap().send(&acp::error_response(id, -32601, "t-code's panel does not offer this"));
        return;
    }
    let (text, options) = acp::permission(params, root);
    let names: Vec<String> = options.iter().map(|(_, name)| quote(name)).collect();
    let prompt = {
        let mut s = shared.lock().unwrap();
        s.asked += 1;
        let prompt = format!("ask{}", s.asked);
        s.asks.push(Ask { prompt: prompt.clone(), id: id.to_string(), options });
        prompt
    };
    busy_line(t, &format!("{} waits for your answer…", agent::SHORT));
    let _ = t.request(&format!(
        r#"view-prompt {{"id":"{CHAT}","prompt":{},"text":{},"choices":[{}]}}"#,
        quote(&prompt),
        quote(&text),
        names.join(",")
    ));
}

/// A session update shown in the panel.
fn show_update(t: &mut Tcode, shared: &Shared, update: &Json, root: &str) {
    match acp::shown(update, root) {
        acp::Shown::Text(text) if !text.is_empty() => {
            let text = {
                let mut s = shared.lock().unwrap();
                s.answer += &text;
                if std::mem::take(&mut s.after_tool) {
                    format!("\n\n{text}")
                } else {
                    text
                }
            };
            extend(t, &text);
        }
        acp::Shown::Thought(_) => busy_line(t, &format!("{} is thinking…", agent::SHORT)),
        acp::Shown::Tool(_, line, title) => {
            shared.lock().unwrap().after_tool = true;
            extend(t, &line);
            busy_line(t, &format!("{title}…"));
        }
        acp::Shown::ToolDone(_, text) => {
            if !text.is_empty() {
                extend(t, &text);
            }
            busy_line(t, &working());
        }
        acp::Shown::Plan(plan) => shared.lock().unwrap().plan = plan,
        acp::Shown::Commands(commands) => shared.lock().unwrap().commands = commands,
        acp::Shown::Option(option, value) => {
            let mut s = shared.lock().unwrap();
            if let Some(o) = s.options.iter().find(|o| o.is_mode() || o.id == option) {
                let id = o.id.clone();
                s.applied.insert(id, value);
            }
        }
        _ => {}
    }
}

/// The agent answered one of the plugin's requests.
fn answered(t: &mut Tcode, shared: &Shared, id: u64, message: &Json) {
    let error = message.get("error");
    let result = message.get("result");
    let what = shared.lock().unwrap().pending.remove(&id);
    match what {
        Some(Pending::Initialize) if *error == Json::Null => {
            let mut s = shared.lock().unwrap();
            s.pictures = result.get("agentCapabilities").get("promptCapabilities").get("image").is_true();
            let root = s.root.clone();
            s.call(Pending::NewSession, |id| acp::new_session(id, &root));
        }
        Some(Pending::NewSession) if *error == Json::Null => {
            {
                let mut s = shared.lock().unwrap();
                s.session = result.get("sessionId").str().map(str::to_string);
                let options = acp::options(result.get("configOptions"));
                if !options.is_empty() {
                    cache_options(&result.get("configOptions").write());
                    s.options = options;
                }
                s.applied.clear();
                s.apply_choice();
                s.flush();
            }
            rebuild_menus(t, shared);
        }
        Some(Pending::SetOption) => {
            let mut s = shared.lock().unwrap();
            s.waiting = s.waiting.saturating_sub(1);
            s.flush();
        }
        Some(Pending::Prompt) => {
            let end = {
                let mut s = shared.lock().unwrap();
                s.busy = false;
                s.stopping = false;
                s.asks.clear();
                let seconds = s.started.take().map_or(0.0, |at| at.elapsed().as_secs_f64());
                let answer = std::mem::take(&mut s.answer);
                let plan = std::mem::take(&mut s.plan);
                s.after_tool = false;
                if *error != Json::Null {
                    error_text(error)
                } else {
                    let n = (!answer.trim().is_empty()).then(|| {
                        s.answers.push(answer);
                        s.answers.len()
                    });
                    turn_end(result.get("stopReason").str().unwrap_or("end_turn"), &plan, seconds, n)
                }
            };
            busy_line(t, "");
            extend(t, &end);
            rebuild_menus(t, shared);
        }
        Some(Pending::Initialize | Pending::NewSession) => {
            {
                let mut s = shared.lock().unwrap();
                s.busy = false;
                s.queued = None;
            }
            busy_line(t, "");
            extend(t, &error_text(error));
        }
        None => {}
    }
}

/// A new conversation: a new session (when the agent runs), the welcome text again.
fn new_conversation(t: &mut Tcode, shared: &Shared) {
    {
        let mut s = shared.lock().unwrap();
        if let (Some(session), true) = (s.session.clone(), s.busy) {
            s.send(&acp::cancel(&session));
        }
        for ask in std::mem::take(&mut s.asks) {
            s.send(&acp::permission_answer(&ask.id, None));
        }
        s.answers.clear();
        s.answer.clear();
        s.plan.clear();
        s.busy = false;
        s.queued = None;
        if s.stdin.is_some() {
            s.session = None;
            let root = s.root.clone();
            s.call(Pending::NewSession, |id| acp::new_session(id, &root));
        }
    }
    busy_line(t, "");
    set_text(t, agent::WELCOME);
}

/// Where the editor is, for the agent's bearings ("" without an open file).
fn chat_context(p: &mut Plugin) -> String {
    let file = p.request("get-file", "").unwrap_or_default();
    if file.is_empty() {
        return String::new();
    }
    let rel = attach::relative(&p.root, &file);
    match p.selection_range() {
        Ok([l1, c1, l2, c2]) if l1 == l2 && c1 == c2 => {
            format!("\n\n(Open in the editor: {rel}, the cursor on line {l1}.)")
        }
        Ok([l1, _, l2, _]) => format!("\n\n(Open in the editor: {rel}, lines {l1}-{l2} selected.)"),
        Err(_) => format!("\n\n(Open in the editor: {rel}.)"),
    }
}

/// The user's message in the panel: who sent it with what, quoted.
fn user_block(text: &str, mode: Option<&str>, attached: &[attach::Attachment]) -> String {
    let who = match mode {
        Some(mode) => format!("**You** · {mode}"),
        None => "**You**".to_string(),
    };
    let quoted: Vec<String> = text.lines().map(|line| format!("> {line}")).collect();
    format!("\n\n---\n\n{who}\n\n{}{}\n\n", quoted.join("\n"), attach::shown(attached))
}

/// The user sent text: it goes to the agent (started, with a session, when it does not run), with the
/// menus' values set first where they changed. /new, /clear and /help are the panel's own.
fn chat_input(p: &mut Plugin, shared: &Shared, event: &Json) -> io::Result<()> {
    let text = event.get("text").str().unwrap_or("").trim().to_string();
    let attached = attach::from_event(event);
    match text.as_str() {
        "/clear" | "/new" => {
            new_conversation(&mut p.t, shared);
            return Ok(());
        }
        "/help" => {
            let help = acp::help(&shared.lock().unwrap().commands);
            extend(&mut p.t, &help);
            return Ok(());
        }
        _ => {}
    }
    let (busy, mode_name) = {
        let mut s = shared.lock().unwrap();
        // the menus' names into the agent's values
        let mut picks: Vec<(String, String)> = Vec::new();
        if let Some(mode) = event.get("mode").str() {
            if let Some(o) = s.options.iter().find(|o| o.is_mode()) {
                if let Some(value) = o.value_named(mode) {
                    picks.push((o.id.clone(), value.to_string()));
                }
            }
        }
        if let Json::Object(selects) = event.get("selects") {
            for (id, name) in selects {
                if let (Some(o), Some(name)) = (s.option_by_name(id), name.str()) {
                    if let Some(value) = o.value_named(name) {
                        picks.push((id.clone(), value.to_string()));
                    }
                }
            }
        }
        for (id, value) in picks {
            s.choice.insert(id, value);
        }
        save_choice(&s.choice);
        (s.busy, event.get("mode").str().map(str::to_string))
    };
    if busy {
        extend(&mut p.t, &format!("\n\n*{} is still answering: wait for it, or press Stop.*\n\n", agent::SHORT));
        return Ok(());
    }
    extend(&mut p.t, &user_block(&text, mode_name.as_deref(), &attached));
    let context = if text.starts_with('/') { String::new() } else { chat_context(p) };
    let running = {
        let mut s = shared.lock().unwrap();
        let blocks = acp::prompt_blocks(&format!("{text}{context}"), &attached, s.pictures || s.stdin.is_none());
        s.queued = Some(blocks);
        s.busy = true;
        s.stdin.is_some()
    };
    if running {
        let mut s = shared.lock().unwrap();
        s.apply_choice();
        s.flush();
    } else if let Err(e) = start_agent(shared, &p.root) {
        let mut s = shared.lock().unwrap();
        s.busy = false;
        s.queued = None;
        drop(s);
        extend(&mut p.t, &e);
        return Ok(());
    }
    busy_line(&mut p.t, &working());
    Ok(())
}

/// A menu beside the box changed: kept for the next message, and for the next start.
fn chat_select(shared: &Shared, select: &str, name: &str) {
    let mut s = shared.lock().unwrap();
    let Some(value) = s.option_by_name(select).and_then(|o| o.value_named(name)).map(str::to_string) else { return };
    s.choice.insert(select.to_string(), value);
    save_choice(&s.choice);
}

/// A permission question's button: its option goes to the agent.
fn chat_choice(t: &mut Tcode, shared: &Shared, prompt: &str, choice: &str) {
    let mut s = shared.lock().unwrap();
    let Some(at) = s.asks.iter().position(|a| a.prompt == prompt) else { return };
    let ask = s.asks.remove(at);
    let option = ask.options.iter().find(|(_, name)| name == choice).map(|(id, _)| id.as_str());
    s.send(&acp::permission_answer(&ask.id, option));
    let waiting = !s.asks.is_empty();
    drop(s);
    busy_line(t, &if waiting { format!("{} waits for your answer…", agent::SHORT) } else { working() });
}

/// Stop: the agent is asked to end the turn; its open questions are answered as cancelled.
fn chat_stop(t: &mut Tcode, shared: &Shared) {
    let prompts: Vec<String> = {
        let mut s = shared.lock().unwrap();
        if !s.busy {
            return;
        }
        s.stopping = true;
        if s.queued.take().is_some() && s.session.is_some() {
            s.busy = false; // the prompt had not gone yet
        }
        if let Some(session) = s.session.clone() {
            s.send(&acp::cancel(&session));
        }
        let asks = std::mem::take(&mut s.asks);
        for ask in &asks {
            s.send(&acp::permission_answer(&ask.id, None));
        }
        asks.into_iter().map(|a| a.prompt).collect()
    };
    for prompt in prompts {
        let _ = t.request(&format!(r#"view-prompt {{"id":"{CHAT}","prompt":{},"choices":[]}}"#, quote(&prompt)));
    }
    let still = shared.lock().unwrap().busy;
    busy_line(t, if still { "Stopping…" } else { "" });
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

// Commands -----------------------------------------------------------------------------------------

fn control_path() -> String {
    format!("{}.{}", env("TCODE_SOCKET"), agent::ID)
}

/// Shows the chat's panel, opening it (with the menus known last) when it is not open.
fn open_chat(p: &mut Plugin) -> io::Result<()> {
    match p.request("view-show", CHAT) {
        Ok(_) => Ok(()),
        Err(e) if is_code(&e, "no-view") => {
            let options = json::parse(&cached_options()).map(|raw| acp::options(&raw)).unwrap_or_default();
            p.request("view-open", &chat_view(&options, &saved_choice(), true, agent::WELCOME)).map(|_| ())
        }
        Err(e) => Err(e),
    }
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

/// The agent's reference to a file and its selected lines, "@src/main.c#L5-10"; no selection: the file.
fn mention(root: &str, file: &str, r: [usize; 4]) -> String {
    let reference = format!("@{}", attach::relative(root, file));
    let [l1, c1, mut l2, c2] = r;
    if l1 == l2 && c1 == c2 {
        return reference;
    }
    if l2 > l1 && c2 == 1 {
        l2 -= 1;
    }
    if l1 == l2 {
        format!("{reference}#L{l1}")
    } else {
        format!("{reference}#L{l1}-{l2}")
    }
}

/// send / ask: the selection's lines or the file referenced in the chat's box.
fn mention_in_chat(selection: bool) -> io::Result<()> {
    let mut p = Plugin::new()?;
    let file = p.request("get-file", "").unwrap_or_default();
    if file.is_empty() {
        p.say("open a file first");
        return Ok(());
    }
    let range = if selection { p.selection_range()? } else { [1, 1, 1, 1] };
    let reference = mention(&p.root, &file, range);
    open_chat(&mut p)?;
    p.request("view-input", &format!("{CHAT} {reference} ")).map(|_| ())
}

/// Takes the commands' requests (`new`) on a socket beside t-code's.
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

/// Holds the chat for the project: opens its panel, then follows its events until t-code closes the
/// connection or stops the plugin (SIGTERM ends it; the agent then sees its input close).
fn start() -> io::Result<()> {
    let mut p = Plugin::new()?;
    let mut events = connect()?;
    events.request("subscribe")?;
    let me = env("TCODE_PLUGIN_ID");
    let shared: Shared = Arc::default();
    let raw = cached_options();
    {
        let mut s = shared.lock().unwrap();
        s.choice = saved_choice();
        s.options = json::parse(&raw).map(|raw| acp::options(&raw)).unwrap_or_default();
        s.shown_options = options_json(&s.options);
    }
    let view = {
        let s = shared.lock().unwrap();
        chat_view(&s.options, &s.choice, false, agent::WELCOME)
    };
    p.request("view-open", &view)?;
    *TRANSCRIPT.lock().unwrap() = agent::WELCOME.to_string();
    // the menus come from the agent: without them known, it starts now to name them
    if shared.lock().unwrap().options.is_empty() && find_program().is_some() {
        let _ = start_agent(&shared, &p.root);
    }
    listen(shared.clone());
    while let Some(line) = events.line()? {
        if tcode::member(&line, "plugin") != me || tcode::member(&line, "id") != CHAT {
            continue;
        }
        match tcode::member(&line, "event").as_str() {
            "view_input" => chat_input(&mut p, &shared, &json::parse(&line).unwrap_or_default())?,
            "view_select" => chat_select(&shared, &tcode::member(&line, "select"), &tcode::member(&line, "value")),
            "view_link" => chat_link(&mut p, &shared, &tcode::member(&line, "link"))?,
            "view_choice" => {
                chat_choice(&mut p.t, &shared, &tcode::member(&line, "prompt"), &tcode::member(&line, "choice"))
            }
            "view_stop" => chat_stop(&mut p.t, &shared),
            _ => {}
        }
    }
    stop_agent(&shared);
    Ok(())
}

fn main() {
    let command = std::env::args().nth(1).unwrap_or_default();
    let result = match command.as_str() {
        "chat" => Plugin::new().and_then(|mut p| open_chat(&mut p)),
        "new" => new_command(),
        "send" => mention_in_chat(true),
        "ask" => mention_in_chat(false),
        "start" => start(),
        _ => {
            eprintln!("{}: unknown command {command:?}", agent::ID);
            std::process::exit(2);
        }
    };
    if let Err(e) = result {
        eprintln!("{}: {e}", agent::ID);
        std::process::exit(1);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn turn_ends() {
        assert_eq!(
            turn_end("end_turn", "", 1.04, Some(2)),
            "\n\n*1.0 s* · [Copy answer](view:copy/2 \"Copy this answer as Markdown\")\n\n"
        );
        assert_eq!(turn_end("cancelled", "", 3.0, Some(1)), "\n\n*Stopped.*\n\n");
        assert_eq!(turn_end("end_turn", "- [x] a", 2.0, None), "\n\n**Plan**\n\n- [x] a\n\n*2.0 s*\n\n");
    }

    #[test]
    fn mentions() {
        assert_eq!(mention("/p", "/p/src/a.c", [1, 1, 1, 1]), "@src/a.c");
        assert_eq!(mention("/p", "/p/src/a.c", [3, 1, 5, 1]), "@src/a.c#L3-4");
        assert_eq!(mention("/p", "/p/src/a.c", [3, 2, 3, 9]), "@src/a.c#L3");
    }

    #[test]
    fn user_blocks() {
        assert_eq!(user_block("a\nb", Some("Plan"), &[]), "\n\n---\n\n**You** · Plan\n\n> a\n> b\n\n");
        assert_eq!(user_block("a", None, &[]), "\n\n---\n\n**You**\n\n> a\n\n");
    }

    #[test]
    fn auth_errors() {
        assert!(is_auth_error(&json::parse(r#"{"code":-32000,"message":"Authentication required"}"#).unwrap()));
        assert!(is_auth_error(&json::parse(r#"{"code":1,"message":"Please log in"}"#).unwrap()));
        assert!(!is_auth_error(&json::parse(r#"{"code":-32603,"message":"Internal error"}"#).unwrap()));
    }

    #[test]
    fn chat_views() {
        let view = chat_view(&[], &HashMap::new(), false, "hi");
        assert!(view.contains(r#""attach":true,"selects":[],"text":"#));
        assert!(!view.contains("modes"));
    }
}
