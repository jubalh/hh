# hh - minimalist filesystem-based XMPP client
hh is a minimalist XMPP client inspired by [ii](https://tools.suckless.org/ii/).
It maps XMPP communication to standard Unix files and directories.

## Directory Tree
When hh connects, it creates:

```
  xmpp/alice@example.com/
  |-- in                       (commands)
  |-- out                      (server events and notices)
  |-- bob@jabber.ccc.de/       (contact)
  |   |-- in                   (send messages to Bob)
  |   `-- out                  (messages and presence from Bob)
  `-- dev@conference.org/      (MUC)
      |-- in                   (send messages to room)
      `-- out                  (messages and room events)
```

Every contact in your roster has its directory populated on connect,
making `ls` your roster list.

## Possibilities
Because `hh` maps XMPP communication directly to the Unix filesystem, you can use standard commandline utilities (`grep`, `tail`, `tmux`, `awk`, etc.) to build custom workflows, filter traffic, and create interactive environments.

For instance, you can use a terminal multiplexer like `tmux` to simulate a chat client tui by dividing your screen into dedicated panes: a top pane running the `hh` process, another pane for server events (`out`), a pane streaming all conversation logs (`tail -f out */out`), and a bottom pane for interactive input.

Input can be provided in several ways: you can write messages using shell redirection (`echo "text" > in`), stream lines continuously using `cat > in`, or use standard text editors like `ed` (`w >> in`) or `vi` (`:.w >> in`).

When chatting primarily with one person, writing from `vi` directly into their file (`:.w >> alice@example.com/in`) lets you take advantage of editor features like spell checking, correction, and word completion before sending.

Standard Unix tools can also be used to filter text streams. Since `hh` obviously does not support OMEMO encryption, you might read a fallback message sent from modern clients. A simple `grep -v` filter (e.g. `tail -f */out | grep -v "I sent you an OMEMO encrypted message"`) allows you to strip out these notices in the first place, keeping your conversation view clean.

Similarly, you can filter out messages from spammers or noisy bots in a MUC based on their JID (e.g. `tail -f */out | grep -v "<spammer@domain.org>"`).

To keep your ignore rules persistent across restarts, you can maintain a plain text file such as `~/.hhignore` containing JIDs, phrases, and words you wish to silence. Passing this file to `grep` (`tail -f out */out | grep -v -F -f ~/.hhignore`) will automatically discard any matching traffic.

Writing custom bots or notification hooks requires nothing more than a basic shell loop reading an `out` file and writing responses into an `in` file. Because every component is just a standard Unix tool, your entire chat setup can easily be scripted into a launcher, allowing you to recreate your complete workspace with one command.

## Building
hh requires libstrophe.

```
  make
  make install
```
