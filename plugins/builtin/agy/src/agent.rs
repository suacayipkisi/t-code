//! Which agent this plugin runs: Google Antigravity's command-line program, agy, as an ACP server
//! (`agy acp`). The rest of the plugin is the same in each of t-code's ACP agent plugins.

/// The plugin's id (its state folder, its control socket).
pub const ID: &str = "agy";
/// What the panel and the messages call it.
pub const NAME: &str = "Agy Agent";
/// The agent itself, in sentences ("Agy is working…").
pub const SHORT: &str = "Agy";
/// The program, looked for on PATH and then in these places under the home folder.
pub const PROGRAM: &str = "agy";
pub const HOME_PLACES: &[&str] = &[".local/bin/agy", ".antigravity/bin/agy"];
/// Its arguments for an ACP server on stdin and stdout.
pub const ARGS: &[&str] = &["acp"];
/// The input box's placeholder.
pub const INPUT: &str = "Ask Agy…";

/// What the panel says before the first message.
pub const WELCOME: &str = "**Agy Agent** runs **agy**, Google Antigravity's own command-line program, in this \
panel (over the Agent Client Protocol).\n\n\
> **Sign in first, in a terminal:** run `agy` and sign in with your own Google account, Gemini Enterprise or a \
Gemini API key. t-code never sees, keeps or sends your sign-in: agy does that itself.\n\n\
Pick from the icons beside the box: the **mode** (what agy may do without asking), the **model** and the \
**thinking level**: agy names them itself, so the list follows your account. Attach pictures and files with the \
two buttons, by pasting a picture, or by dropping files on the box.\n\n\
Anything agy's settings do not allow already asks you first. `/new` starts a new conversation, `/help` lists \
agy's commands. [New chat](view:new \"Start a new conversation\")";

/// Said when the program is not there.
pub const NOT_INSTALLED: &str = "\n\n**agy is not installed.** Install Google Antigravity's command line \
(https://antigravity.google), run `agy` once in a terminal to sign in, then ask again. The Plugins window shows \
how (Needs).\n\n";

/// Said when the agent wants a sign-in.
pub const NOT_SIGNED_IN: &str = "\n\n**agy needs you to sign in.** Run `agy` in a terminal and sign in with your \
own account (or set your Gemini API key there), then ask again: t-code never handles your sign-in.\n\n";
