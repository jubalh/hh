/*
 * (C) 2026 Michael Vetter <jubalh@iodoru.org>
 * SPDX-License-Identifier: MIT
 */

#include <sys/select.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <ctype.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <strophe.h>

#ifndef VERSION
#define VERSION "0.1"
#endif

#define MSG_MAX 2048

typedef enum {
	TYPE_ROOT,
	TYPE_CHAT,
	TYPE_MUC
} Type;

typedef struct Item Item;
struct Item {
	int fdin;
	char jid[256];
	char muc_nick[64];
	char inpath[PATH_MAX];
	char outpath[PATH_MAX];
	Type type;
	Item *next;
};

static volatile sig_atomic_t isrunning = 1;
static int xmpp_inited = 0;
static Item *items = NULL;
static Item *itemroot = NULL;
static char xmppdir[PATH_MAX] = "./xmpp";
static char acctpath[PATH_MAX];
static char my_jid[256];
static char my_bare[256];
static char *password = NULL;
static char *host = NULL;
static unsigned long port = 5222;

static xmpp_ctx_t *ctx = NULL;
static xmpp_conn_t *conn = NULL;

static void cleanup(void);
static void create_dirtree(const char *dir);
static void get_timestamp(char *buf, size_t len);
static void usage(void);

static Item *item_new(const char *jid, Type type);
static Item *item_find(const char *jid);
static Item *item_join(const char *jid, Type type);
static int   item_open(Item *i);
static int   item_reopen(Item *i);
static void  item_close(Item *i);
static void  item_print(Item *i, const char *msg);
static void  item_status(Item *i, const char *fmt, ...);
static void  item_msg(Item *i, const char *sender, const char *body);

static void  send_chat_msg(const char *to, const char *body, int groupchat);
static void  send_presence(const char *show, const char *status);
static void  send_roster_remove(const char *jid);
static void  send_sub_response(const char *jid, const char *type);

static void  proc_root_input(char *buf);
static void  proc_item_input(Item *i, char *buf);
static void  handle_item_input(Item *i);
static int   read_line(int fd, char *buf, size_t bufsiz);
static void  sighandler(int sig);

static void conn_handler(xmpp_conn_t *conn, xmpp_conn_event_t status, int error,
                         xmpp_stream_error_t *stream_error, void *userdata);
static int  handle_message(xmpp_conn_t *conn, xmpp_stanza_t *stanza, void *userdata);
static int  handle_presence(xmpp_conn_t *conn, xmpp_stanza_t *stanza, void *userdata);
static int  handle_roster_reply(xmpp_conn_t *conn, xmpp_stanza_t *stanza, void *userdata);
static int  handle_roster_push(xmpp_conn_t *conn, xmpp_stanza_t *stanza, void *userdata);

static void
usage(void)
{
	fprintf(stderr, "usage: hh -j jid [-p pass | -k env_var] [-d dir] [-s host] [-P port] [-v]\n");
	exit(1);
}

static void
create_dirtree(const char *dir)
{
	char tmp[PATH_MAX], *p;
	struct stat st;
	size_t len;

	snprintf(tmp, sizeof(tmp), "%s", dir);
	len = strlen(tmp);
	if (len > 0 && tmp[len - 1] == '/')
		tmp[len - 1] = '\0';

	if (stat(tmp, &st) != -1 && S_ISDIR(st.st_mode))
		return;

	for (p = tmp + 1; *p; p++) {
		if (*p != '/')
			continue;
		*p = '\0';
		if (stat(tmp, &st) == -1 && mkdir(tmp, S_IRWXU) == -1 && errno != EEXIST)
			err(1, "mkdir: %s", tmp);
		*p = '/';
	}
	if (stat(tmp, &st) == -1 && mkdir(tmp, S_IRWXU) == -1 && errno != EEXIST)
		err(1, "mkdir: %s", tmp);
}

static int
item_open(Item *i)
{
	int fd;

	if (mkfifo(i->inpath, 0600) == -1 && errno != EEXIST)
		return -1;

	i->fdin = -1;
	fd = open(i->inpath, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd == -1)
		return -1;
	i->fdin = fd;
	return 0;
}

static int
item_reopen(Item *i)
{
	if (i->fdin >= 0) {
		close(i->fdin);
		i->fdin = -1;
	}
	return item_open(i);
}

static Item *
item_new(const char *jid, Type type)
{
	Item *i;
	char dir[PATH_MAX];
	int outfd;

	if (!(i = calloc(1, sizeof(Item))))
		err(1, "calloc");

	if (jid)
		snprintf(i->jid, sizeof(i->jid), "%s", jid);
	i->type = type;

	if (jid && jid[0]) {
		if (snprintf(dir, sizeof(dir), "%s/%s", acctpath, jid) >= (int)sizeof(dir))
			errx(1, "path too long");
		create_dirtree(dir);
		snprintf(i->inpath, sizeof(i->inpath), "%s/in", dir);
		snprintf(i->outpath, sizeof(i->outpath), "%s/out", dir);
	} else {
		create_dirtree(acctpath);
		snprintf(i->inpath, sizeof(i->inpath), "%s/in", acctpath);
		snprintf(i->outpath, sizeof(i->outpath), "%s/out", acctpath);
	}

	if ((outfd = open(i->outpath, O_CREAT | O_WRONLY | O_APPEND | O_CLOEXEC, 0600)) != -1)
		close(outfd);

	if (item_open(i) == -1) {
		warn("cannot open item fifo: %s", i->inpath);
		free(i);
		return NULL;
	}

	i->next = items;
	items = i;
	return i;
}

static Item *
item_find(const char *jid)
{
	Item *i;

	for (i = items; i; i = i->next) {
		if (i->type == TYPE_ROOT && (!jid || !jid[0]))
			return i;
		if (jid && !strcmp(jid, i->jid))
			return i;
	}
	return NULL;
}

static Item *
item_join(const char *jid, Type type)
{
	Item *i;

	if (!(i = item_find(jid)))
		i = item_new(jid, type);
	return i;
}

static void
item_close(Item *i)
{
	Item *p;

	if (i == itemroot)
		return;

	if (i->fdin >= 0) {
		close(i->fdin);
		i->fdin = -1;
	}
	unlink(i->inpath);

	if (items == i) {
		items = items->next;
	} else {
		for (p = items; p && p->next != i; p = p->next)
			;
		if (p && p->next == i)
			p->next = i->next;
	}
	free(i);
}

static void
get_timestamp(char *buf, size_t len)
{
	time_t t = time(NULL);
	struct tm *tm = localtime(&t);
	strftime(buf, len, "%Y-%m-%d %H:%M:%S", tm);
}

static void
item_print(Item *i, const char *msg)
{
	FILE *fp;
	char timebuf[32];

	if (!(fp = fopen(i->outpath, "a")))
		return;

	get_timestamp(timebuf, sizeof(timebuf));
	fprintf(fp, "%s %s\n", timebuf, msg);
	fclose(fp);
}

static void
item_status(Item *i, const char *fmt, ...)
{
	char buf[MSG_MAX];
	char formatted[MSG_MAX];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);

	snprintf(formatted, sizeof(formatted), "-- %s", buf);
	item_print(i, formatted);
}

static void
item_msg(Item *i, const char *sender, const char *body)
{
	FILE *fp;
	char timebuf[32];
	const char *p, *next;
	int first = 1;

	if (!(fp = fopen(i->outpath, "a")))
		return;

	get_timestamp(timebuf, sizeof(timebuf));

	p = body;
	while (p && *p) {
		next = strchr(p, '\n');
		if (first) {
			if (next)
				fprintf(fp, "%s <%s> %.*s\n", timebuf, sender, (int)(next - p), p);
			else
				fprintf(fp, "%s <%s> %s\n", timebuf, sender, p);
			first = 0;
		} else {
			if (next)
				fprintf(fp, "| %.*s\n", (int)(next - p), p);
			else
				fprintf(fp, "| %s\n", p);
		}
		if (!next)
			break;
		p = next + 1;
	}
	fclose(fp);
}

static int
read_line(int fd, char *buf, size_t bufsiz)
{
	size_t i = 0;
	char c = '\0';

	while (i + 1 < bufsiz) {
		if (read(fd, &c, sizeof(char)) != sizeof(char))
			return -1;
		if (c == '\n')
			break;
		buf[i++] = c;
	}
	buf[i] = '\0';
	return 0;
}

static void
send_chat_msg(const char *to, const char *body, int groupchat)
{
	xmpp_stanza_t *msg;

	if (!conn || !body || !body[0])
		return;

	msg = xmpp_message_new(ctx, groupchat ? "groupchat" : "chat", to, NULL);
	xmpp_message_set_body(msg, body);
	xmpp_send(conn, msg);
	xmpp_stanza_release(msg);
}

static void
send_presence(const char *show, const char *status)
{
	xmpp_stanza_t *pres, *child;

	if (!conn)
		return;

	pres = xmpp_presence_new(ctx);
	if (show && show[0]) {
		child = xmpp_stanza_new(ctx);
		xmpp_stanza_set_name(child, "show");
		xmpp_stanza_set_text(child, show);
		xmpp_stanza_add_child(pres, child);
		xmpp_stanza_release(child);
	}
	if (status && status[0]) {
		child = xmpp_stanza_new(ctx);
		xmpp_stanza_set_name(child, "status");
		xmpp_stanza_set_text(child, status);
		xmpp_stanza_add_child(pres, child);
		xmpp_stanza_release(child);
	}
	xmpp_send(conn, pres);
	xmpp_stanza_release(pres);
}

static void
send_sub_response(const char *jid, const char *type)
{
	xmpp_stanza_t *pres;

	if (!conn || !jid || !type)
		return;

	pres = xmpp_presence_new(ctx);
	xmpp_stanza_set_to(pres, jid);
	xmpp_stanza_set_type(pres, type);
	xmpp_send(conn, pres);
	xmpp_stanza_release(pres);
}

static void
send_roster_remove(const char *jid)
{
	xmpp_stanza_t *iq, *query, *item;

	if (!conn || !jid)
		return;

	iq = xmpp_iq_new(ctx, "set", NULL);
	query = xmpp_stanza_new(ctx);
	xmpp_stanza_set_name(query, "query");
	xmpp_stanza_set_ns(query, XMPP_NS_ROSTER);

	item = xmpp_stanza_new(ctx);
	xmpp_stanza_set_name(item, "item");
	xmpp_stanza_set_attribute(item, "jid", jid);
	xmpp_stanza_set_attribute(item, "subscription", "remove");

	xmpp_stanza_add_child(query, item);
	xmpp_stanza_release(item);

	xmpp_stanza_add_child(iq, query);
	xmpp_stanza_release(query);

	xmpp_send(conn, iq);
	xmpp_stanza_release(iq);
}

static void
proc_root_input(char *buf)
{
	char *p, *arg, *msg;
	char cmd;
	Item *i;

	p = buf;
	while (isspace(*p))
		p++;
	if (!*p)
		return;

	cmd = *p++;
	while (isspace(*p))
		p++;

	switch (cmd) {
	case 'm': /* message / open contact: m <jid> [text] */
		arg = p;
		while (*p && !isspace(*p))
			p++;
		if (*p) {
			*p++ = '\0';
			while (isspace(*p))
				p++;
			msg = p;
		} else {
			msg = NULL;
		}

		if (!arg[0]) {
			item_status(itemroot, "usage: m <jid> [text]");
			return;
		}

		i = item_join(arg, TYPE_CHAT);
		if (i && msg && msg[0]) {
			item_msg(i, my_bare, msg);
			send_chat_msg(i->jid, msg, 0);
		}
		break;

	case 'c': /* close item: c <jid> */
		arg = p;
		while (*p && !isspace(*p))
			p++;
		*p = '\0';

		if (!arg[0]) {
			item_status(itemroot, "usage: c <jid>");
			return;
		}

		i = item_find(arg);
		if (i) {
			if (i->type == TYPE_MUC) {
				char room_nick[320];
				snprintf(room_nick, sizeof(room_nick), "%s/%s", i->jid, i->muc_nick);
				send_sub_response(room_nick, "unavailable");
			}
			item_status(itemroot, "closed conversation: %s", i->jid);
			item_close(i);
		} else {
			item_status(itemroot, "conversation not found: %s", arg);
		}
		break;

	case 'j': /* join MUC room: j <room@domain/nick> */
		arg = p;
		while (*p && !isspace(*p))
			p++;
		*p = '\0';

		if (!(p = strchr(arg, '/')) || !p[1]) {
			item_status(itemroot, "usage: j <room@domain/nickname>");
			return;
		}
		*p = '\0';
		msg = p + 1; /* nickname */

		i = item_join(arg, TYPE_MUC);
		if (i) {
			char room_nick[320];
			snprintf(i->muc_nick, sizeof(i->muc_nick), "%s", msg);
			snprintf(room_nick, sizeof(room_nick), "%s/%s", i->jid, i->muc_nick);

			send_sub_response(room_nick, NULL);
			item_status(i, "joined %s as %s", i->jid, i->muc_nick);
		}
		break;

	case 's': /* status: s <o|a|d|x> [msg] */
		if (!*p) {
			item_status(itemroot, "usage: s <o|a|d|x> [status message]");
			return;
		}
		cmd = *p++;
		while (isspace(*p))
			p++;
		msg = *p ? p : NULL;

		switch (cmd) {
		case 'o':
			send_presence(NULL, msg);
			item_status(itemroot, "status: online%s%s", msg ? " - " : "", msg ? msg : "");
			break;
		case 'a':
			send_presence("away", msg);
			item_status(itemroot, "status: away%s%s", msg ? " - " : "", msg ? msg : "");
			break;
		case 'd':
			send_presence("dnd", msg);
			item_status(itemroot, "status: dnd%s%s", msg ? " - " : "", msg ? msg : "");
			break;
		case 'x':
			send_presence("xa", msg);
			item_status(itemroot, "status: xa%s%s", msg ? " - " : "", msg ? msg : "");
			break;
		default:
			item_status(itemroot, "unknown status state: %c (use o, a, d, x)", cmd);
			break;
		}
		break;

	case '+': /* subscribe / accept: + <jid> */
		arg = p;
		while (*p && !isspace(*p))
			p++;
		*p = '\0';

		if (!arg[0]) {
			item_status(itemroot, "usage: + <jid>");
			return;
		}
		send_sub_response(arg, "subscribed");
		send_sub_response(arg, "subscribe");
		item_status(itemroot, "sent subscription request/approval to %s", arg);
		break;

	case '-': /* unsubscribe / decline: - <jid> */
		arg = p;
		while (*p && !isspace(*p))
			p++;
		*p = '\0';

		if (!arg[0]) {
			item_status(itemroot, "usage: - <jid>");
			return;
		}
		send_sub_response(arg, "unsubscribed");
		send_sub_response(arg, "unsubscribe");
		item_status(itemroot, "declined/revoked subscription for %s", arg);
		break;

	case 'r': /* roster remove: r <jid> */
		arg = p;
		while (*p && !isspace(*p))
			p++;
		*p = '\0';

		if (!arg[0]) {
			item_status(itemroot, "usage: r <jid>");
			return;
		}
		send_roster_remove(arg);
		i = item_find(arg);
		if (i)
			item_close(i);
		item_status(itemroot, "removed %s from roster", arg);
		break;

	case 'q': /* quit */
		send_sub_response(NULL, "unavailable");
		item_status(itemroot, "quitting");
		isrunning = 0;
		if (conn)
			xmpp_disconnect(conn);
		break;

	default:
		item_status(itemroot, "unknown command: %c (available: m, c, j, s, +, -, r, q)", cmd);
		break;
	}
}

static void
proc_item_input(Item *i, char *buf)
{
	if (!buf || !buf[0])
		return;

	item_msg(i, my_bare, buf);
	send_chat_msg(i->jid, buf, i->type == TYPE_MUC);
}

static void
handle_item_input(Item *i)
{
	char buf[MSG_MAX];

	if (read_line(i->fdin, buf, sizeof(buf)) == -1) {
		if (item_reopen(i) == -1)
			item_close(i);
		return;
	}

	if (i == itemroot)
		proc_root_input(buf);
	else
		proc_item_input(i, buf);
}

static void
conn_handler(xmpp_conn_t *conn, xmpp_conn_event_t status, int error,
             xmpp_stream_error_t *stream_error, void *userdata)
{
	(void)error;
	(void)stream_error;
	(void)userdata;

	if (status == XMPP_CONN_CONNECT) {
		const char *bound_jid = xmpp_conn_get_bound_jid(conn);
		item_status(itemroot, "connected as %s", bound_jid ? bound_jid : my_jid);

		/* Send available presence */
		send_presence(NULL, NULL);

		/* Request roster */
		xmpp_stanza_t *iq = xmpp_iq_new(ctx, "get", "roster_init");
		xmpp_stanza_t *query = xmpp_stanza_new(ctx);
		xmpp_stanza_set_name(query, "query");
		xmpp_stanza_set_ns(query, XMPP_NS_ROSTER);
		xmpp_stanza_add_child(iq, query);
		xmpp_stanza_release(query);

		xmpp_id_handler_add(conn, handle_roster_reply, "roster_init", ctx);
		xmpp_send(conn, iq);
		xmpp_stanza_release(iq);

	} else {
		item_status(itemroot, "disconnected from server");
		isrunning = 0;
	}
}

static int
handle_message(xmpp_conn_t *conn, xmpp_stanza_t *stanza, void *userdata)
{
	const char *from, *type;
	char *bare, *resource, *body;
	Item *i;

	(void)conn;
	(void)userdata;

	type = xmpp_stanza_get_type(stanza);
	if (type && !strcmp(type, "error"))
		return 1;

	from = xmpp_stanza_get_from(stanza);
	if (!from)
		return 1;

	body = xmpp_message_get_body(stanza);
	if (!body)
		return 1;

	bare = xmpp_jid_bare(ctx, from);
	resource = xmpp_jid_resource(ctx, from);

	if (type && !strcmp(type, "groupchat")) {
		i = item_find(bare);
		if (i) {
			/* Skip reflection */
			if (!resource || strcmp(resource, i->muc_nick) != 0)
				item_msg(i, resource ? resource : bare, body);
		}
	} else {
		/* 1:1 message */
		i = item_find(bare);
		if (!i)
			i = item_join(bare, TYPE_CHAT);
		item_msg(i, bare, body);
	}

	xmpp_free(ctx, bare);
	if (resource)
		xmpp_free(ctx, resource);
	xmpp_free(ctx, body);

	return 1;
}

static int
handle_presence(xmpp_conn_t *conn, xmpp_stanza_t *stanza, void *userdata)
{
	const char *from, *type;
	char *bare, *resource;
	Item *i;

	(void)conn;
	(void)userdata;

	from = xmpp_stanza_get_from(stanza);
	if (!from)
		return 1;

	type = xmpp_stanza_get_type(stanza);
	bare = xmpp_jid_bare(ctx, from);
	resource = xmpp_jid_resource(ctx, from);

	if (type && !strcmp(type, "subscribe")) {
		item_status(itemroot, "subscription request from %s (use '+ %s' to accept, '- %s' to decline)",
		            bare, bare, bare);
	} else if (type && !strcmp(type, "subscribed")) {
		item_status(itemroot, "%s accepted your subscription request", bare);
	} else if (type && !strcmp(type, "unsubscribe")) {
		item_status(itemroot, "%s unsubscribed from your presence", bare);
	} else if (type && !strcmp(type, "unsubscribed")) {
		item_status(itemroot, "%s declined/revoked your subscription", bare);
	} else {
		i = item_find(bare);
		if (i) {
			if (type && !strcmp(type, "unavailable")) {
				if (i->type == TYPE_MUC && resource)
					item_status(i, "%s has left the room", resource);
				else
					item_status(i, "%s is offline", bare);
			} else {
				xmpp_stanza_t *show_el = xmpp_stanza_get_child_by_name(stanza, "show");
				xmpp_stanza_t *status_el = xmpp_stanza_get_child_by_name(stanza, "status");
				char *show_txt = show_el ? xmpp_stanza_get_text(show_el) : NULL;
				char *status_txt = status_el ? xmpp_stanza_get_text(status_el) : NULL;

				if (i->type == TYPE_MUC && resource) {
					if (status_txt)
						item_status(i, "%s is %s: %s", resource, show_txt ? show_txt : "online", status_txt);
				} else {
					if (status_txt && show_txt)
						item_status(i, "%s is %s: %s", bare, show_txt, status_txt);
					else if (status_txt)
						item_status(i, "%s is online: %s", bare, status_txt);
					else if (show_txt)
						item_status(i, "%s is %s", bare, show_txt);
					else
						item_status(i, "%s is online", bare);
				}

				if (show_txt)
					xmpp_free(ctx, show_txt);
				if (status_txt)
					xmpp_free(ctx, status_txt);
			}
		}
	}

	xmpp_free(ctx, bare);
	if (resource)
		xmpp_free(ctx, resource);

	return 1;
}

static int
handle_roster_reply(xmpp_conn_t *conn, xmpp_stanza_t *stanza, void *userdata)
{
	xmpp_stanza_t *query, *item;
	const char *item_jid, *sub;
	char *bare;

	(void)conn;
	(void)userdata;

	query = xmpp_stanza_get_child_by_name(stanza, "query");
	if (!query)
		return 0;

	for (item = xmpp_stanza_get_children(query); item; item = xmpp_stanza_get_next(item)) {
		item_jid = xmpp_stanza_get_attribute(item, "jid");
		sub = xmpp_stanza_get_attribute(item, "subscription");
		if (!item_jid)
			continue;
		if (sub && !strcmp(sub, "remove"))
			continue;

		bare = xmpp_jid_bare(ctx, item_jid);
		if (bare) {
			item_join(bare, TYPE_CHAT);
			xmpp_free(ctx, bare);
		}
	}

	item_status(itemroot, "roster synchronized");
	return 0;
}

static int
handle_roster_push(xmpp_conn_t *conn, xmpp_stanza_t *stanza, void *userdata)
{
	xmpp_stanza_t *query, *item, *reply;
	const char *item_jid, *sub;
	char *bare;
	Item *i;

	(void)userdata;

	query = xmpp_stanza_get_child_by_name(stanza, "query");
	if (query) {
		for (item = xmpp_stanza_get_children(query); item; item = xmpp_stanza_get_next(item)) {
			item_jid = xmpp_stanza_get_attribute(item, "jid");
			sub = xmpp_stanza_get_attribute(item, "subscription");
			if (!item_jid)
				continue;

			bare = xmpp_jid_bare(ctx, item_jid);
			if (sub && !strcmp(sub, "remove")) {
				i = item_find(bare);
				if (i)
					item_close(i);
				item_status(itemroot, "%s removed from roster", bare);
			} else {
				item_join(bare, TYPE_CHAT);
				item_status(itemroot, "%s added to roster", bare);
			}
			if (bare)
				xmpp_free(ctx, bare);
		}
	}

	reply = xmpp_stanza_reply(stanza);
	xmpp_stanza_set_type(reply, "result");
	xmpp_send(conn, reply);
	xmpp_stanza_release(reply);

	return 1;
}

static void
sighandler(int sig)
{
	(void)sig;
	isrunning = 0;
}

static void
cleanup(void)
{
	Item *i, *next;

	if (itemroot)
		item_status(itemroot, "shutting down");

	for (i = items; i; i = next) {
		next = i->next;
		if (i->fdin >= 0)
			close(i->fdin);
		unlink(i->inpath);
		free(i);
	}
	items = NULL;
	itemroot = NULL;

	if (conn) {
		xmpp_conn_release(conn);
		conn = NULL;
	}
	if (ctx) {
		xmpp_ctx_free(ctx);
		ctx = NULL;
	}
	if (xmpp_inited) {
		xmpp_shutdown();
		xmpp_inited = 0;
	}
}

int
main(int argc, char *argv[])
{
	struct sigaction sa;
	char *bare;
	int opt;

	while ((opt = getopt(argc, argv, "d:j:p:k:s:P:v")) != -1) {
		switch (opt) {
		case 'd':
			snprintf(xmppdir, sizeof(xmppdir), "%s", optarg);
			break;
		case 'j':
			snprintf(my_jid, sizeof(my_jid), "%s", optarg);
			break;
		case 'p':
			password = optarg;
			break;
		case 'k':
			if (!(password = getenv(optarg)))
				errx(1, "environment variable '%s' not set", optarg);
			break;
		case 's':
			host = optarg;
			break;
		case 'P':
			port = strtoul(optarg, NULL, 10);
			if (!port || port > 65535)
				errx(1, "invalid port: %s", optarg);
			break;
		case 'v':
			puts("hh-" VERSION);
			return 0;
		default:
			usage();
		}
	}

	if (!my_jid[0])
		usage();

	atexit(cleanup);

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = sighandler;
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	xmpp_initialize();
	xmpp_inited = 1;
	ctx = xmpp_ctx_new(NULL, NULL);
	if (!ctx)
		errx(1, "cannot create xmpp context");

	bare = xmpp_jid_bare(ctx, my_jid);
	if (!bare)
		errx(1, "invalid JID: %s", my_jid);
	snprintf(my_bare, sizeof(my_bare), "%s", bare);
	xmpp_free(ctx, bare);

	/* Account directory: <xmppdir>/<my_bare> */
	snprintf(acctpath, sizeof(acctpath), "%s/%s", xmppdir, my_bare);
	create_dirtree(acctpath);

	/* Root item */
	itemroot = item_new("", TYPE_ROOT);
	if (!itemroot)
		errx(1, "cannot create master item");

	item_status(itemroot, "starting hh for %s", my_bare);

	/* Create XMPP connection */
	conn = xmpp_conn_new(ctx);
	if (!conn)
		errx(1, "cannot create xmpp connection");

	xmpp_conn_set_jid(conn, my_jid);
	if (password)
		xmpp_conn_set_pass(conn, password);

	/* Set up handlers */
	xmpp_handler_add(conn, handle_message, NULL, "message", NULL, ctx);
	xmpp_handler_add(conn, handle_presence, NULL, "presence", NULL, ctx);
	xmpp_handler_add(conn, handle_roster_push, XMPP_NS_ROSTER, "iq", "set", ctx);

	item_status(itemroot, "connecting to server...");
	if (xmpp_connect_client(conn, host, port, conn_handler, ctx) != XMPP_EOK)
		errx(1, "connection failed");

	while (isrunning) {
		fd_set rfds;
		int maxfd = -1;
		struct timeval tv;
		Item *i, *inext;
		int r;

		FD_ZERO(&rfds);
		for (i = items; i; i = i->next) {
			if (i->fdin >= 0 && i->fdin < FD_SETSIZE) {
				FD_SET(i->fdin, &rfds);
				if (i->fdin > maxfd)
					maxfd = i->fdin;
			}
		}

		tv.tv_sec = 0;
		tv.tv_usec = 100000;

		r = select(maxfd + 1, &rfds, NULL, NULL, &tv);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			break;
		}

		if (r > 0) {
			for (i = items; i; i = inext) {
				inext = i->next;
				if (i->fdin >= 0 && i->fdin < FD_SETSIZE && FD_ISSET(i->fdin, &rfds))
					handle_item_input(i);
			}
		}

		xmpp_run_once(ctx, 0);
	}

	return 0;
}
