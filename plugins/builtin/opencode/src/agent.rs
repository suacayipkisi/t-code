//! Which agent this plugin runs: OpenCode, the open-source coding agent, as an ACP server
//! (`opencode acp`). The rest of the plugin is the same in each of t-code's ACP agent plugins.

/// The plugin's id (its state folder, its control socket).
pub const ID: &str = "opencode";
/// What the panel and the messages call it.
pub const NAME: &str = "OpenCode Agent";
/// The agent itself, in sentences ("OpenCode is working…").
pub const SHORT: &str = "OpenCode";
/// The program, looked for on PATH and then in these places under the home folder.
pub const PROGRAM: &str = "opencode";
pub const HOME_PLACES: &[&str] = &[".opencode/bin/opencode", ".local/bin/opencode", ".npm-global/bin/opencode"];
/// Its arguments for an ACP server on stdin and stdout.
pub const ARGS: &[&str] = &["acp"];
/// The input box's placeholder.
pub const INPUT: &str = "Ask OpenCode…";

/// What the panel says before the first message.
pub const WELCOME: &str = "**OpenCode Agent** runs **opencode**, the open-source coding agent, in this panel \
(over the Agent Client Protocol).\n\n\
> **Its models:** OpenCode's own free models work without signing in. For others, sign in to a provider \
yourself in a terminal (`opencode auth login`) with your own account or API key: t-code never sees, keeps or \
sends it.\n\n\
Pick from the icons beside the box: the **mode** (Build changes files, Plan only reads and plans) and the \
**model**: OpenCode names them itself, so the list follows the providers you signed in to. Attach pictures and \
files with the two buttons, by pasting a picture, or by dropping files on the box.\n\n\
Anything OpenCode's settings do not allow already asks you first. `/new` starts a new conversation, `/help` \
lists OpenCode's commands. [New chat](view:new \"Start a new conversation\")";

/// Said when the program is not there.
pub const NOT_INSTALLED: &str = "\n\n**opencode is not installed.** Install it (`curl -fsSL \
https://opencode.ai/install | bash`, or `npm install -g opencode-ai`), then ask again. The Plugins window shows \
how (Needs).\n\n";

/// Said when the agent wants a sign-in.
pub const NOT_SIGNED_IN: &str = "\n\n**OpenCode needs a provider sign-in for this model.** Run `opencode auth \
login` in a terminal and sign in with your own account or API key, or pick one of OpenCode's free models, then \
ask again: t-code never handles your sign-in.\n\n";
