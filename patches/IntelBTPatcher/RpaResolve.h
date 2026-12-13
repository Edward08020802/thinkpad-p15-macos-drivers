//
//  RpaResolve.h
//  IntelBTPatcher
//
//  Host-side resolution of Bluetooth LE Resolvable Private Addresses (RPAs).
//
//  Why: on Intel controllers bluetoothd runs in "third party dongle" mode. It never loads
//  peer IRKs into the controller (Apple does that with Broadcom vendor commands), yet it
//  still connects to iCloud-paired devices (iPhone for Instant Hotspot, ...) by putting the
//  peer's *identity* address into the Filter Accept List. The phone only ever advertises
//  with RPAs, so the controller never sees a matching advert and every connect times out.
//
//  What this does, for peers configured at runtime (identity address + IRK):
//   - watches LE Advertising Report events and remembers the peer's current connectable RPA;
//   - rewrites LE Add/Remove Device To/From Filter Accept List and direct LE Create
//     Connection commands that name the identity address so they name that RPA instead;
//   - rewrites the matching LE Connection Complete event back to the identity address, so
//     bluetoothd sees exactly the connection it asked for.
//  Everything else passes through untouched.
//
//  This header has no kernel dependencies so it can be unit tested in user space. The
//  includer defines RPA_AES_CTX, RPA_AES_SETKEY(ctx, key16_msb_first),
//  RPA_AES_BLOCK(ctx, in16, out16) and RPA_LOG(fmt, ...).
//

#ifndef RpaResolve_h
#define RpaResolve_h

#define RPA_MAX_PEERS       4
#define RPA_MAX_AGE_NS      (120ULL * 1000000000ULL)   // only substitute an RPA seen in the last 2 min
#define RPA_SUB_MATCH_NS    (600ULL * 1000000000ULL)   // map conn-complete back within 10 min

struct RpaPeer {
    bool        valid;
    uint8_t     idType;         // 0 = public, 1 = random static
    uint8_t     idAddr[6];      // HCI byte order (LSB first)
    RPA_AES_CTX ctx;            // key schedule for the peer IRK
    uint8_t     lastRpa[6];     // last connectable RPA that resolved to this peer (HCI order)
    uint64_t    lastSeenNs;     // 0 = never
    uint8_t     falRpa[6];      // RPA we put into the controller FAL in place of the identity
    bool        falActive;
    uint8_t     subRpa[6];      // last RPA handed to the controller (FAL or direct connect)
    uint64_t    subNs;
    uint32_t    nResolved, nSubs, nConns, nNoRpa;
};

struct RpaState {
    RpaPeer peers[RPA_MAX_PEERS];
};

static inline bool rpaAddrEq(const uint8_t *a, const uint8_t *b)
{
    return memcmp(a, b, 6) == 0;
}

static inline bool rpaIsResolvable(const uint8_t a[6])
{
    return (a[5] & 0xC0) == 0x40;
}

// ah(IRK, prand) == hash ?  Address in HCI order: a[0..2] = hash, a[3..5] = prand (LSB first).
static inline bool rpaMatches(RpaPeer &p, const uint8_t a[6])
{
    uint8_t in[16] = {0}, out[16] = {0};
    in[13] = a[5]; in[14] = a[4]; in[15] = a[3];           // r' = 0^104 || prand (MSB first)
    RPA_AES_BLOCK(p.ctx, in, out);
    return out[13] == a[2] && out[14] == a[1] && out[15] == a[0];
}

static inline int rpaHexNibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Reads `count` bytes of hex (':' and '-' separators ignored). Returns chars consumed or -1.
static inline int rpaParseHex(const char *s, uint8_t *out, int count)
{
    const char *p = s;
    for (int i = 0; i < count; i++) {
        while (*p == ':' || *p == '-') p++;
        int hi = rpaHexNibble(p[0]);
        int lo = hi < 0 ? -1 : rpaHexNibble(p[1]);
        if (hi < 0 || lo < 0) return -1;
        out[i] = (uint8_t)((hi << 4) | lo);
        p += 2;
    }
    return (int)(p - s);
}

// Config string: "<identity addr as displayed>,<type 0|1>,<IRK hex as stored by macOS (LSB first)>"
// entries separated by ';'. Empty string clears. Returns number of peers, or -1 on parse error.
static inline int rpaParseConfig(const char *s, RpaPeer out[RPA_MAX_PEERS])
{
    memset(out, 0, sizeof(RpaPeer) * RPA_MAX_PEERS);
    int n = 0;
    const char *p = s;
    while (*p == ' ' || *p == '\n') p++;
    while (*p) {
        if (n >= RPA_MAX_PEERS) return -1;
        uint8_t disp[6], irk[16];
        int used = rpaParseHex(p, disp, 6);
        if (used < 0) return -1;
        p += used;
        if (*p++ != ',') return -1;
        if (*p != '0' && *p != '1') return -1;
        uint8_t type = (uint8_t)(*p++ - '0');
        if (*p++ != ',') return -1;
        used = rpaParseHex(p, irk, 16);
        if (used < 0) return -1;
        p += used;
        RpaPeer &peer = out[n++];
        peer.valid = true;
        peer.idType = type;
        for (int i = 0; i < 6; i++) peer.idAddr[i] = disp[5 - i];
        uint8_t key[16];
        for (int i = 0; i < 16; i++) key[i] = irk[15 - i];
        RPA_AES_SETKEY(peer.ctx, key);
        memset(key, 0, sizeof(key));
        memset(irk, 0, sizeof(irk));
        while (*p == ' ' || *p == '\n') p++;
        if (*p == ';') p++;
        while (*p == ' ' || *p == '\n') p++;
    }
    return n;
}

static inline int rpaPeerCount(const RpaState &st)
{
    int n = 0;
    for (int i = 0; i < RPA_MAX_PEERS; i++) if (st.peers[i].valid) n++;
    return n;
}

static inline RpaPeer *rpaFindIdentity(RpaState &st, uint8_t type, const uint8_t *addr)
{
    for (int i = 0; i < RPA_MAX_PEERS; i++) {
        RpaPeer &p = st.peers[i];
        if (p.valid && p.idType == type && rpaAddrEq(p.idAddr, addr)) return &p;
    }
    return nullptr;
}

#define RPA_FMT_ADDR "%02X:%02X:%02X:%02X:%02X:%02X"
#define RPA_ARG_ADDR(a) (a)[5], (a)[4], (a)[3], (a)[2], (a)[1], (a)[0]

// HCI event packet (starting at the event code). Read only.
static inline void rpaOnAdvReport(RpaState &st, const uint8_t *ev, size_t len, uint64_t nowNs)
{
    if (len < 4 || ev[0] != 0x3E || ev[2] != 0x02) return;
    size_t n = ev[3], off = 4;
    for (size_t i = 0; i < n; i++) {
        if (off + 9 > len) return;
        uint8_t evType = ev[off], addrType = ev[off + 1];
        const uint8_t *a = ev + off + 2;
        size_t dlen = ev[off + 8];
        off += 9 + dlen + 1;
        if (off > len) return;
        if (addrType != 1 || !rpaIsResolvable(a)) continue;
        if (evType != 0x00 && evType != 0x01) continue;            // connectable only
        for (int k = 0; k < RPA_MAX_PEERS; k++) {
            RpaPeer &p = st.peers[k];
            if (!p.valid) continue;
            if (p.lastSeenNs && rpaAddrEq(p.lastRpa, a)) { p.lastSeenNs = nowNs; break; }
            if (rpaMatches(p, a)) {
                memcpy(p.lastRpa, a, 6);
                p.lastSeenNs = nowNs;
                p.nResolved++;
                RPA_LOG("peer " RPA_FMT_ADDR " now advertising as " RPA_FMT_ADDR, RPA_ARG_ADDR(p.idAddr), RPA_ARG_ADDR(a));
                break;
            }
        }
    }
}

static inline bool rpaFresh(const RpaPeer &p, uint64_t nowNs)
{
    return p.lastSeenNs && nowNs >= p.lastSeenNs && nowNs - p.lastSeenNs <= RPA_MAX_AGE_NS;
}

// HCI command packet (opcode LSB first, len, params). May modify in place; returns true if it did.
static inline bool rpaOnCommand(RpaState &st, uint8_t *pkt, size_t len, uint64_t nowNs)
{
    if (len < 3) return false;
    uint16_t op = (uint16_t)(pkt[0] | (pkt[1] << 8));
    size_t plen = pkt[2];
    uint8_t *prm = pkt + 3;
    if (3 + plen > len) return false;
    switch (op) {
        case 0x0C03:    // HCI_Reset: controller FAL is gone
        case 0x2010:    // LE_Clear_Filter_Accept_List
            for (int k = 0; k < RPA_MAX_PEERS; k++) st.peers[k].falActive = false;
            return false;
        case 0x2011: {  // LE_Add_Device_To_Filter_Accept_List(type, addr)
            if (plen < 7) return false;
            RpaPeer *p = rpaFindIdentity(st, prm[0], prm + 1);
            if (!p) return false;
            if (!rpaFresh(*p, nowNs)) {
                p->nNoRpa++;
                RPA_LOG("FAL add for " RPA_FMT_ADDR ": no recent advert, left as is", RPA_ARG_ADDR(p->idAddr));
                return false;
            }
            prm[0] = 0x01;
            memcpy(prm + 1, p->lastRpa, 6);
            memcpy(p->falRpa, p->lastRpa, 6);
            p->falActive = true;
            memcpy(p->subRpa, p->lastRpa, 6);
            p->subNs = nowNs;
            p->nSubs++;
            RPA_LOG("FAL add " RPA_FMT_ADDR " -> " RPA_FMT_ADDR, RPA_ARG_ADDR(p->idAddr), RPA_ARG_ADDR(p->lastRpa));
            return true;
        }
        case 0x2012: {  // LE_Remove_Device_From_Filter_Accept_List(type, addr)
            if (plen < 7) return false;
            RpaPeer *p = rpaFindIdentity(st, prm[0], prm + 1);
            if (!p || !p->falActive) return false;
            prm[0] = 0x01;
            memcpy(prm + 1, p->falRpa, 6);
            p->falActive = false;
            RPA_LOG("FAL remove " RPA_FMT_ADDR " -> " RPA_FMT_ADDR, RPA_ARG_ADDR(p->idAddr), RPA_ARG_ADDR(p->falRpa));
            return true;
        }
        case 0x200D: {  // LE_Create_Connection: direct connect (filter policy 0) to the identity
            if (plen < 25 || prm[4] != 0x00) return false;
            RpaPeer *p = rpaFindIdentity(st, prm[5], prm + 6);
            if (!p) return false;
            if (!rpaFresh(*p, nowNs)) {
                p->nNoRpa++;
                RPA_LOG("direct connect to " RPA_FMT_ADDR ": no recent advert, left as is", RPA_ARG_ADDR(p->idAddr));
                return false;
            }
            prm[5] = 0x01;
            memcpy(prm + 6, p->lastRpa, 6);
            memcpy(p->subRpa, p->lastRpa, 6);
            p->subNs = nowNs;
            p->nSubs++;
            RPA_LOG("direct connect " RPA_FMT_ADDR " -> " RPA_FMT_ADDR, RPA_ARG_ADDR(p->idAddr), RPA_ARG_ADDR(p->lastRpa));
            return true;
        }
        default:
            return false;
    }
}

// HCI event packet. Rewrites LE Connection Complete from a substituted RPA back to the identity.
static inline bool rpaOnConnComplete(RpaState &st, uint8_t *ev, size_t len, uint64_t nowNs)
{
    if (len < 14 || ev[0] != 0x3E || ev[2] != 0x01) return false;
    uint8_t status = ev[3];
    uint8_t *peerType = ev + 7;
    uint8_t *peer = ev + 8;
    if (*peerType != 0x01 || !rpaIsResolvable(peer)) return false;
    for (int k = 0; k < RPA_MAX_PEERS; k++) {
        RpaPeer &p = st.peers[k];
        if (!p.valid || !p.subNs || !rpaAddrEq(p.subRpa, peer)) continue;
        if (nowNs < p.subNs || nowNs - p.subNs > RPA_SUB_MATCH_NS) continue;
        *peerType = p.idType;
        memcpy(peer, p.idAddr, 6);
        if (status == 0) p.nConns++;
        RPA_LOG("conn complete status 0x%02x from " RPA_FMT_ADDR " reported as " RPA_FMT_ADDR,
                status, RPA_ARG_ADDR(p.subRpa), RPA_ARG_ADDR(p.idAddr));
        return true;
    }
    return false;
}

#endif /* RpaResolve_h */
