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

## Building
hh requires libstrophe.

```
  make
  make install
```
