// SPDX-License-Identifier: MIT
/* Private to the network worker. wifi.profile remains the authoritative,
 * backwards-compatible last connection; wifi.history holds a bounded MRU. */
#ifndef NETWORK_PROFILES_H
#define NETWORK_PROFILES_H

#include <sys/file.h>

#define WIFI_HISTORY_LIMIT 8
/* Persistent file signatures must remain readable across upgrades. */
#define WIFI_PROFILE_MAGIC "LUCKFOX-WIFI-1\n"
#define WIFI_HISTORY_MAGIC "LUCKFOX-WIFI-HISTORY-1\n"
#define WIFI_PROFILE_BYTES 192
#define WIFI_ARCHIVE_BYTES (sizeof(WIFI_HISTORY_MAGIC) + WIFI_HISTORY_LIMIT * WIFI_PROFILE_BYTES)

static int profile_directory(void) {
    int fd = open(net.state_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -errno;
    struct stat st;
    if (fstat(fd, &st) || st.st_uid != geteuid() || (st.st_mode & 077)) {
        close(fd);
        return -EACCES;
    }
    return fd;
}

static int profile_read_file(int dir, const char *name, char *buf, size_t size) {
    int fd = openat(dir, name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -errno;
    struct stat st;
    int rc = -EACCES;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
        st.st_nlink != 1 || (st.st_mode & 077)) goto done;
    rc = -EBADMSG;
    if (st.st_size <= 0 || st.st_size >= (off_t)size) goto done;
    size_t len = (size_t)st.st_size, pos = 0;
    while (pos < len) {
        ssize_t n = read(fd, buf + pos, len - pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { rc = n < 0 ? -errno : -EIO; goto done; }
        pos += (size_t)n;
    }
    buf[len] = 0;
    if (!memchr(buf, 0, len)) rc = 0;
done:
    close(fd);
    return rc;
}

static int parse_profile_fields(char *fields, const char *separator, XtWifiConnectRequest *r) {
    memset(r, 0, sizeof(*r));
    char *ssid = strsep(&fields, separator);
    char *security_field = strsep(&fields, separator);
    char *hidden = strsep(&fields, separator);
    int value;
    if (!fields || !ssid || !security_field || !hidden || strlen(fields) > 64 ||
        number(security_field, &value) || number(hidden, &r->hidden)) return -EBADMSG;
    int n = hex_decode(ssid, (unsigned char *)r->ssid, XT_WIFI_SSID_BYTES);
    if (n <= 0) return -EBADMSG;
    r->ssid[n] = 0;
    r->security = (XtWifiSecurity)value;
    copy_text(r->password, sizeof(r->password), fields);
    return validate_request(r) ? -EBADMSG : 0;
}

static int read_last_profile(int dir, XtWifiConnectRequest *r) {
    char buf[256];
    int rc = profile_read_file(dir, "wifi.profile", buf, sizeof(buf));
    if (!rc) {
        size_t n = strlen(buf);
        if (strncmp(buf, WIFI_PROFILE_MAGIC, sizeof(WIFI_PROFILE_MAGIC) - 1) || buf[n-1] != '\n') rc = -EBADMSG;
        else {
            buf[n-1] = 0;
            rc = parse_profile_fields(buf + sizeof(WIFI_PROFILE_MAGIC) - 1, "\n", r);
        }
    }
    erase(buf, sizeof(buf));
    if (rc) erase(r, sizeof(*r));
    return rc;
}

/* A credential-free, identity-specific marker bridges interrupted deletes.
 * Keep it after cleanup only when an OEM copy can reappear on restart. */
static int forgotten_name(const char *ssid, XtWifiSecurity security, char name[96]) {
    unsigned char identity[33]={(unsigned char)security}, digest[XIAOTAI_SHA256_BYTES];
    size_t n=strlen(ssid);
    if (!n || n >= sizeof identity) return -EINVAL;
    memcpy(identity+1,ssid,n);
    if (xiaotai_sha256(identity, n+1, digest) != XIAOTAI_OK) return -EIO;
    strcpy(name,".wifi-forgotten-");
    hex_encode(digest,sizeof(digest),name+strlen(name));
    return 0;
}
static int forgotten_at(int dir,const char *ssid,XtWifiSecurity security) {
    char name[96]; struct stat st;
    if (forgotten_name(ssid,security,name)) return -EIO;
    if (!fstatat(dir,name,&st,AT_SYMLINK_NOFOLLOW)) return 1;
    return errno==ENOENT?0:-errno;
}
static int profile_forgotten(const char *ssid,XtWifiSecurity security) {
    if (!ssid || !*ssid || strnlen(ssid,33)>32 || security<XT_WIFI_OPEN || security>XT_WIFI_WPA2_PSK) return 0;
    int dir=profile_directory();
    if (dir<0) return dir;
    int rc=forgotten_at(dir,ssid,security); close(dir); return rc;
}
static int profile_has_forget_markers(void) {
    int fd=profile_directory();
    if (fd<0) return fd;
    DIR *dir=fdopendir(fd);
    if (!dir) { int rc=-errno; close(fd); return rc; }
    struct dirent *entry;
    int found=0;
    errno=0;
    while ((entry=readdir(dir))) {
        const char *prefix=".wifi-forgotten-";
        if (!strncmp(entry->d_name,prefix,strlen(prefix)) && strlen(entry->d_name+strlen(prefix))==64) {
            found=1; break;
        }
    }
    if (!found && errno) found=-errno;
    closedir(dir); return found;
}
static int forget_marker_clear(int dir,const char *ssid,XtWifiSecurity security) {
    char name[96];
    if (forgotten_name(ssid,security,name)) return -EIO;
    if (unlinkat(dir,name,0)) return errno==ENOENT?0:-errno;
    return fsync(dir)?-errno:0;
}
static int finish_forget(const char *ssid,XtWifiSecurity security) {
    int dir=profile_directory();
    if (dir<0) return dir;
    int rc=flock(dir,LOCK_EX|LOCK_NB)?-errno:forget_marker_clear(dir,ssid,security);
    close(dir); return rc;
}
static int load_profile(XtWifiConnectRequest *r) {
    int dir = profile_directory();
    if (dir < 0) { erase(r, sizeof(*r)); return dir; }
    int rc = read_last_profile(dir, r);
    if (!rc && forgotten_at(dir,r->ssid,r->security)) { erase(r,sizeof(*r)); rc=-ENOENT; }
    close(dir);
    return rc;
}

static int profile_matches(const XtWifiConnectRequest *a, const XtWifiConnectRequest *b) {
    return a->security == b->security && !strcmp(a->ssid, b->ssid);
}

/* The archive has one line per older network. A damaged line never supplies
 * credentials or invalidates other complete lines. No secrets enter snapshots. */
static int read_profile_list(int dir, XtWifiConnectRequest out[WIFI_HISTORY_LIMIT], int *primary) {
    memset(out, 0, sizeof(*out) * WIFI_HISTORY_LIMIT);
    int rc = read_last_profile(dir, out);
    if (rc && rc != -ENOENT && rc != -EBADMSG) return rc;
    int count = *primary = !rc;
    char buf[WIFI_ARCHIVE_BYTES];
    rc = profile_read_file(dir, "wifi.history", buf, sizeof(buf));
    if (!rc && !strncmp(buf, WIFI_HISTORY_MAGIC, sizeof(WIFI_HISTORY_MAGIC)-1)) {
        char *line = buf + sizeof(WIFI_HISTORY_MAGIC)-1, *next;
        while (count < WIFI_HISTORY_LIMIT && (next = strchr(line, '\n'))) {
            *next = 0;
            XtWifiConnectRequest candidate;
            if (!parse_profile_fields(line, "\t", &candidate)) {
                int i = 0;
                while (i < count && !profile_matches(out+i, &candidate)) ++i;
                if (i == count) out[count++] = candidate;
            }
            erase(&candidate, sizeof(candidate));
            line = next+1;
        }
    }
    erase(buf, sizeof(buf));
    if (!rc || rc == -ENOENT || rc == -EBADMSG) return count;
    return rc;
}

static int exclude_forgotten(int dir,XtWifiConnectRequest *profiles,int count) {
    int keep=0;
    for (int i=0;i<count;++i) {
        int blocked=forgotten_at(dir,profiles[i].ssid,profiles[i].security);
        if (blocked<0) return blocked;
        if (blocked) continue;
        if (i!=keep) profiles[keep]=profiles[i];
        ++keep;
    }
    if (keep<count) erase(profiles+keep,(size_t)(count-keep)*sizeof(*profiles));
    return keep;
}
static int load_profiles(XtWifiConnectRequest out[WIFI_HISTORY_LIMIT]) {
    int dir = profile_directory(), primary = 0;
    if (dir < 0) { erase(out, sizeof(*out)*WIFI_HISTORY_LIMIT); return dir; }
    int n = read_profile_list(dir, out, &primary);
    /* An inaccessible archive must not break an independently valid active profile. */
    if (n<0 && primary) n=1;
    if (n>=0) n=exclude_forgotten(dir,out,n);
    if (n<0) erase(out,sizeof(*out)*WIFI_HISTORY_LIMIT);
    close(dir);
    return n;
}

static int profile_format(char *buf, size_t size, const char *prefix, char separator,
                          const XtWifiConnectRequest *r) {
    char ssid[65];
    hex_encode((const unsigned char *)r->ssid, strlen(r->ssid), ssid);
    int n = snprintf(buf, size, "%s%s%c%d%c%d%c%s\n", prefix, ssid, separator, r->security,
                     separator, r->hidden, separator, r->password);
    return n < 0 || (size_t)n >= size ? -EOVERFLOW : n;
}

/* With an exclusive directory lock a crash-left staging file can be safely
 * unlinked before creating a new 0600 entry. Never open the old staging inode. */
static int profile_replace(int dir, const char *name, const char *text, size_t size) {
    const char *stage = ".wifi-memory.pending";
    if (unlinkat(dir, stage, 0) && errno != ENOENT) return -errno;
    int fd = openat(dir, stage, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return -errno;
    int rc = 0;
    size_t pos = 0;
    while (pos < size) {
        ssize_t n = write(fd, text + pos, size - pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { rc = n < 0 ? -errno : -EIO; break; }
        pos += (size_t)n;
    }
    if (!rc && fsync(fd)) rc = -errno;
    if (close(fd) && !rc) rc = -errno;
    if (!rc && renameat(dir, stage, dir, name)) rc = -errno;
    if (!rc && fsync(dir)) rc = -errno;
    if (rc) unlinkat(dir, stage, 0);
    return rc;
}

static int forget_profile(const char *ssid,XtWifiSecurity security) {
    int dir=profile_directory();
    if (dir<0) return dir;
    int rc=0, primary=0;
    XtWifiConnectRequest saved[WIFI_HISTORY_LIMIT];
    char buf[WIFI_ARCHIVE_BYTES]=WIFI_HISTORY_MAGIC, name[96];
    if (flock(dir,LOCK_EX|LOCK_NB)) { rc=-errno; goto done; }
    int count=read_profile_list(dir,saved,&primary);
    if (count<0) { rc=count; goto done; }
    if ((rc=forgotten_name(ssid,security,name))) goto done;
    int fd=openat(dir,name,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
    if (fd<0 && errno!=EEXIST) { rc=-errno; goto done; }
    if (fd>=0) close(fd);
    if (fsync(dir)) { rc=-errno; goto done; }
    int keep=exclude_forgotten(dir,saved,count);
    if (keep<0) { rc=keep; goto done; }
    if (keep==count) goto done;
    if (!keep) {
        if (unlinkat(dir,".wifi-memory.pending",0) && errno!=ENOENT) { rc=-errno; goto done; }
        if (unlinkat(dir,"wifi.history",0) && errno!=ENOENT) { rc=-errno; goto done; }
        if (unlinkat(dir,"wifi.profile",0) && errno!=ENOENT) { rc=-errno; goto done; }
        rc=fsync(dir)?-errno:0; goto done;
    }
    size_t used=sizeof(WIFI_HISTORY_MAGIC)-1;
    for (int i=0;i<keep;++i) {
        if ((rc=make_psk(saved+i))) goto done;
        int n=profile_format(buf+used,sizeof(buf)-used,"",'\t',saved+i);
        if (n<0) { rc=n; goto done; }
        used+=(size_t)n;
    }
    if ((rc=profile_replace(dir,"wifi.history",buf,used))) goto done;
    int n=profile_format(buf,sizeof(buf),WIFI_PROFILE_MAGIC,'\n',saved);
    rc=n<0?n:profile_replace(dir,"wifi.profile",buf,(size_t)n);
done:
    erase(saved,sizeof(saved)); erase(buf,sizeof(buf)); close(dir); return rc;
}

/* Called only after authenticated association and a fresh DHCP ACK. Commit
 * the old primary to the archive before replacing it. An interruption leaves
 * a readable old or new primary; the loader discards duplicate identities. */
static int save_profile(const XtWifiConnectRequest *r) {
    int rc = validate_request(r);
    if (rc) return rc;
    int dir = profile_directory();
    if (dir < 0) return dir;
    if (flock(dir, LOCK_EX | LOCK_NB)) { rc = -errno; close(dir); return rc; }
    XtWifiConnectRequest saved[WIFI_HISTORY_LIMIT], confirmed = *r;
    char buf[WIFI_ARCHIVE_BYTES] = WIFI_HISTORY_MAGIC;
    int primary = 0, count = read_profile_list(dir, saved, &primary);
    if ((rc = make_psk(&confirmed))) goto done;
    int rejoined=forgotten_at(dir,confirmed.ssid,confirmed.security);
    if (rejoined<0) { rc=rejoined; goto done; }
    if (primary && !rejoined &&
        profile_matches(saved, &confirmed) && saved[0].hidden == confirmed.hidden &&
        !strcmp(saved[0].password, confirmed.password)) { rc = 0; goto done; }
    if (count < 0) { rc = count; goto done; }
    count=exclude_forgotten(dir,saved,count);
    if (count<0) { rc=count; goto done; }
    if (count || rejoined) {
        /* Keep the confirmed target as a spare. While promoting a previously
         * remembered B, a crash between renames must leave B recoverable even
         * though the primary is still A. A first-ever primary needs no spare. */
        size_t used = sizeof(WIFI_HISTORY_MAGIC)-1;
        int n = profile_format(buf+used, sizeof(buf)-used, "", '\t', &confirmed);
        if (n < 0) { rc = n; goto done; }
        used += (size_t)n;
        for (int i = 0, added = 1; i < count && added < WIFI_HISTORY_LIMIT; ++i) {
            if (profile_matches(saved+i, &confirmed)) continue;
            if ((rc = make_psk(saved+i))) goto done;
            n = profile_format(buf+used, sizeof(buf)-used, "", '\t', saved+i);
            if (n < 0) { rc = n; goto done; }
            used += (size_t)n;
            ++added;
        }
        if ((rc = profile_replace(dir, "wifi.history", buf, used))) goto done;
    }
    int n = profile_format(buf, sizeof(buf), WIFI_PROFILE_MAGIC, '\n', &confirmed);
    rc = n < 0 ? n : profile_replace(dir, "wifi.profile", buf, (size_t)n);
    if (!rc) rc=forget_marker_clear(dir,confirmed.ssid,confirmed.security);
done:
    erase(saved, sizeof(saved));
    erase(&confirmed, sizeof(confirmed));
    erase(buf, sizeof(buf));
    close(dir);
    return rc;
}
#endif
