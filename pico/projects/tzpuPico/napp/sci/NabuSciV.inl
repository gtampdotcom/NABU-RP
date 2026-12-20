// ---------------------------------------------------------------------------
// SCI0's text parser, ported from ScummVM's (engines/sci/parser/vocabulary.cpp, grammar.cpp, said.cpp and
// engines/sci/engine/kparse.cpp; GPLv2 or later, the ScummVM team). The words (vocab 0) with their
// suffixes (vocab 901) are looked up; the grammar (vocab 900) is made into Greibach normal form rules
// once, and each typed sentence is parsed with them into a tree. kSaid matches the scripts' said
// specs against that tree. Its memory is a block from the top of the resource cache, in PSRAM.
// ---------------------------------------------------------------------------
#define SV_SIZE         (384u * 1024u)
#define SV_NODES        500
#define SV_LIST         1536                        // Rules in one list.
#define SV_WORDS        24                          // Words in a sentence.
#define SV_ALT          4                           // Meanings of one word.
#define SV_WLEN         24                          // Longest word kept.
#define SV_SYN          256

#define SV_OPAREN       0xFF000000u
#define SV_CPAREN       0xFE000000u
#define SV_TCLASS       0x10000u
#define SV_TGROUP       0x20000u
#define SV_SLEAF        0x40000u
#define SV_SWORD        0x80000u
#define SV_NONNT        (SV_OPAREN | SV_TCLASS | SV_TGROUP | SV_SLEAF | SV_SWORD)
#define SV_TERMINAL     (SV_TCLASS | SV_TGROUP)

enum { SVN_WORD = 4, SVN_LEAF = 5, SVN_BRANCH = 6 };

typedef struct { char w[SV_WLEN]; uint16_t cls, grp; } t_SvWord;
typedef struct { char alt[12], ws[12]; int16_t rc; uint16_t cm; uint8_t altn, wsn; } t_SvSuffix;
typedef struct { int16_t id; uint16_t data[10]; } t_SvBranch;
typedef struct { uint16_t id; uint8_t first, nsp; uint16_t len, pad; uint32_t d[]; } t_SvRule;
typedef struct { t_SvRule **r; int n; } t_SvList;
typedef struct t_SvNode { int type, value; struct t_SvNode *left, *right; } t_SvNode;
typedef struct { uint16_t cls, grp; } t_SvMeaning;
typedef struct { t_SvMeaning m[SV_ALT]; int n; } t_SvToken;

static uint8_t    *svMem;                           // The block; svCur..svEnd is free.
static uint8_t    *svCur, *svEnd, *svBase;          // svBase: where each parse's rules start.
static t_SvWord   *svWords;
static int         svWordN;
static bool        svSorted;
static t_SvSuffix *svSuf;
static int         svSufN;
static t_SvBranch *svBr;
static int         svBrN;
static t_SvRule  **svRules;                         // The GNF rules.
static int         svRuleN;
static t_SvRule  **svListMem[4];
static bool        svFull;                          // A list or the memory ran out.
static t_SvNode   *svPn, *svSn;                     // The parse tree, the said tree.
static uint16_t   (*svSyn)[2];
static int         svSynN;
static bool        svOn, svValid;                   // A parser game; the parse tree is good.
static uint16_t    svEvent, svPronoun = 0x1000, svParserPtr;
static int         sel_syntaxFail = -2, sel_wordFail = -2, sel_claimed = -2;
static int         svParses, svSyntaxFails, svWordFails, svSaids;      // For the log.

static void *svAlloc(uint32_t n)
{
    n = (n + 7u) & ~7u;
    if (svCur + n > svEnd)
    {
        svFull = true;
        return NULL;
    }
    void *p = svCur;
    svCur += n;
    return p;
}

static uint32_t svRuleSize(int len) { return (uint32_t)((sizeof(t_SvRule) + 4u * (uint32_t)len + 7u) & ~7u); }

static t_SvRule *svRuleNew(int len)
{
    t_SvRule *r = (t_SvRule *)svAlloc(svRuleSize(len));
    if (r)
    {
        memset(r, 0, sizeof(*r));
        r->len = (uint16_t)len;
    }
    return r;
}

static bool svRuleSame(const t_SvRule *a, const t_SvRule *b)
{
    return a->id == b->id && a->first == b->first && a->nsp == b->nsp && a->len == b->len &&
           memcmp(a->d, b->d, 4u * a->len) == 0;
}

// Adds r to the end of l unless it is there; a new rule that is not wanted gives its memory back.
static void svAdd(t_SvList *l, t_SvRule *r, bool fresh)
{
    if (r == NULL || r->len == 0)
        return;
    for (int i = 0; i < l->n; i++)
        if (svRuleSame(l->r[i], r))
        {
            if (fresh && (uint8_t *)r + svRuleSize(r->len) == svCur)
                svCur = (uint8_t *)r;
            return;
        }
    if (l->n >= SV_LIST)
    {
        svFull = true;
        return;
    }
    l->r[l->n++] = r;
}

static t_SvRule *svInsert(const t_SvRule *turkey, const t_SvRule *stuffing)
{
    int f = turkey->first;
    while (f < turkey->len && (turkey->d[f] & SV_NONNT))
        f++;
    if (f == turkey->len || turkey->d[f] != stuffing->id)
        return NULL;
    t_SvRule *r = svRuleNew(turkey->len - 1 + stuffing->len);
    if (r == NULL)
        return NULL;
    r->id = turkey->id;
    r->first = (uint8_t)(f + stuffing->first);
    r->nsp = (uint8_t)(turkey->nsp + stuffing->nsp - 1);
    memcpy(r->d, turkey->d, 4u * f);
    memcpy(r->d + f, stuffing->d, 4u * stuffing->len);
    memcpy(r->d + f + stuffing->len, turkey->d + f + 1, 4u * (turkey->len - f - 1));
    return r;
}

static t_SvRule *svSatisfy(const t_SvRule *rule, const t_SvToken *w)
{
    if (!rule->nsp)
        return NULL;
    uint32_t dep = rule->d[rule->first], ms[SV_ALT];
    int n = 0;
    for (int i = 0; i < w->n; i++)
        if (((dep & SV_TCLASS) && ((dep & 0xFFFF) & w->m[i].cls)) || ((dep & SV_TGROUP) && ((dep & 0xFFFF) & w->m[i].grp)))
            ms[n++] = SV_SWORD | w->m[i].grp;
    if (n == 0)
        return NULL;
    t_SvRule *r = svRuleNew(rule->len - 1 + n);
    if (r == NULL)
        return NULL;
    r->id = rule->id;
    r->nsp = (uint8_t)(rule->nsp - 1);
    memcpy(r->d, rule->d, 4u * rule->first);
    memcpy(r->d + rule->first, ms, 4u * n);
    memcpy(r->d + rule->first + n, rule->d + rule->first + 1, 4u * (rule->len - rule->first - 1));
    if (r->nsp)
        for (int i = rule->first; i < r->len; i++)
            if (!(r->d[i] & SV_NONNT) || (r->d[i] & SV_TERMINAL))
            {
                r->first = (uint8_t)i;
                break;
            }
    return r;
}

// A grammar branch as a rule: 0x146 a class, 0x14D a group, 0x154 a word, others above 0x140 a subtree.
static t_SvRule *svBranchRule(const t_SvBranch *b)
{
    int tokens = 0, tp = 0;
    while (tp < 10 && b->data[tp])
    {
        uint16_t t = b->data[tp];
        tp += 2;
        if (t == 0x146 || t == 0x14D || t == 0x154) tokens += 1;
        else if (t > 0x140)                         tokens += 5;
        else                                        return NULL;
    }
    t_SvRule *r = svRuleNew(tokens);
    if (r == NULL)
        return NULL;
    r->id = (uint16_t)b->id;
    r->nsp = (uint8_t)(tp >> 1);
    int at = 0;
    for (int i = 0; i < tp; i += 2)
    {
        uint32_t t = b->data[i], v = b->data[i + 1];
        if (t == 0x146)      r->d[at++] = v | SV_TCLASS;
        else if (t == 0x14D) r->d[at++] = v | SV_TGROUP;
        else if (t == 0x154) r->d[at++] = v | SV_SWORD;
        else
        {
            r->d[at++] = SV_OPAREN;
            r->d[at++] = t | SV_SLEAF;
            r->d[at++] = v | SV_SLEAF;
            if (i == 0)
                r->first = (uint8_t)at;
            r->d[at++] = v;
            r->d[at++] = SV_CPAREN;
        }
    }
    return r;
}

static bool svBuildGnf(void)
{
    t_SvList nt = { svListMem[0], 0 }, tl = { svListMem[1], 0 }, nn = { svListMem[2], 0 }, tlist = { svListMem[3], 0 };
    uint8_t *mark = svCur;
    for (int i = 1; i < svBrN; i++)
        svAdd(&nt, svBranchRule(&svBr[i]), true);
    int split = nt.n;
    for (int i = 1; i < nt.n; i++)
        if (nt.r[i]->d[nt.r[i]->first] & SV_TERMINAL)
        {
            split = i;
            break;
        }
    for (int i = split; i < nt.n; i++)
        tl.r[tl.n++] = nt.r[i];
    nt.n = split;
    for (int it = 0; it < 30; it++)
    {
        nn.n = 0;
        for (int a = 0; a < nt.n; a++)
            for (int b = 0; b < tl.n; b++)
                svAdd(&nn, svInsert(nt.r[a], tl.r[b]), true);
        for (int b = 0; b < tl.n; b++)
            svAdd(&tlist, tl.r[b], false);
        t_SvRule **t = tl.r; tl.r = nn.r; nn.r = t;
        tl.n = nn.n;
        if (tl.n == 0)
            break;
    }
    if (svFull)
        return false;
    // Keep the rules only, packed from mark (they lie in order above it), then their table.
    uint8_t *dst = mark;
    for (int i = 0; i < tlist.n; i++)
    {
        uint32_t sz = svRuleSize(tlist.r[i]->len);
        memmove(dst, tlist.r[i], sz);
        tlist.r[i] = (t_SvRule *)dst;
        dst += sz;
    }
    svCur = dst;
    svRules = (t_SvRule **)svAlloc((uint32_t)(tlist.n * sizeof(t_SvRule *)));
    if (svRules == NULL)
        return false;
    memcpy(svRules, tlist.r, tlist.n * sizeof(t_SvRule *));
    svRuleN = tlist.n;
    svBase = svCur;
    return true;
}

static bool svLoad(void)
{
    uint32_t len;
    svCur = svMem;
    svEnd = svMem + SV_SIZE;
    svFull = false;
    for (int i = 0; i < 4; i++)
        svListMem[i] = (t_SvRule **)svAlloc(SV_LIST * sizeof(t_SvRule *));
    svPn = (t_SvNode *)svAlloc(SV_NODES * sizeof(t_SvNode));
    svSn = (t_SvNode *)svAlloc(SV_NODES * sizeof(t_SvNode));
    svSyn = (uint16_t (*)[2])svAlloc(SV_SYN * 4);
    // Words: after 26 offsets, each a count of letters kept from the one before, its letters (the last
    // with 0x80), its class and group in three bytes. SCI0: a word given twice keeps the last.
    uint8_t *v = sciLoad(SR_VOCAB, 0, &len);
    if (v == NULL || len < 60 || svFull)
        return false;
    int n = 0;
    for (uint32_t p = 52; p < len; )
    {
        p++;
        n++;
        while (p < len && v[p++] < 0x80)
            ;
        p += 3;
    }
    svWords = (t_SvWord *)svAlloc((uint32_t)n * sizeof(t_SvWord));
    if (svWords == NULL)
        return false;
    char cur[64];
    svWordN = 0;
    svSorted = true;
    for (uint32_t p = 52; p + 1 < len; )
    {
        int k = v[p++];
        uint8_t c;
        if (k > 62) k = 62;
        do
        {
            c = v[p++];
            if (k < 63) cur[k++] = (char)(c & 0x7F);
        } while (c < 0x80 && p < len);
        cur[k] = 0;
        if (p + 3 > len)
            break;
        t_SvWord *w = svWordN && strncmp(svWords[svWordN - 1].w, cur, SV_WLEN - 1) == 0 ? &svWords[svWordN - 1] : &svWords[svWordN++];
        strncpy(w->w, cur, SV_WLEN - 1);
        w->w[SV_WLEN - 1] = 0;
        w->cls = (uint16_t)((v[p] << 4) | (v[p + 1] >> 4));
        w->grp = (uint16_t)(v[p + 2] | ((v[p + 1] & 15) << 8));
        p += 3;
    }
    for (int i = 1; i < svWordN; i++)
        if (strcmp(svWords[i - 1].w, svWords[i].w) >= 0)
            svSorted = false;
    // Suffixes: alternative ending, 0; its class (big-endian); '*'; the dictionary's ending, 0; the
    // classes it is for (big-endian); one more byte.
    svSufN = 0;
    v = sciLoad(SR_VOCAB, 901, &len);
    svSuf = (t_SvSuffix *)svAlloc(64 * sizeof(t_SvSuffix));
    if (svSuf == NULL)
        return false;
    for (uint32_t p = 1; v && p + 1 < len && v[p + 1] != 0xFF && svSufN < 64; )
    {
        t_SvSuffix *s = &svSuf[svSufN];
        uint32_t e = p;
        while (e < len && v[e]) e++;
        if (e + 4 >= len) break;
        uint32_t an = e - p;
        memcpy(s->alt, v + p, an < 11 ? an : 11); s->alt[an < 11 ? an : 11] = 0; s->altn = (uint8_t)strlen(s->alt);
        p = e + 1;
        s->rc = (int16_t)((v[p] << 8) | v[p + 1]);
        p += 3;
        e = p;
        while (e < len && v[e]) e++;
        if (e + 3 >= len) break;
        uint32_t wn = e - p;
        memcpy(s->ws, v + p, wn < 11 ? wn : 11); s->ws[wn < 11 ? wn : 11] = 0; s->wsn = (uint8_t)strlen(s->ws);
        p = e + 1;
        s->cm = (uint16_t)((v[p] << 8) | v[p + 1]);
        p += 3;
        if (an < 12 && wn < 12)
            svSufN++;
    }
    // Branches: 20 bytes each, an id and nine words.
    v = sciLoad(SR_VOCAB, 900, &len);
    if (v == NULL || len < 20)
        return false;
    svBrN = (int)(len / 20);
    svBr = (t_SvBranch *)svAlloc((uint32_t)svBrN * sizeof(t_SvBranch));
    if (svBr == NULL)
        return false;
    for (int i = 0; i < svBrN; i++)
    {
        svBr[i].id = (int16_t)sciLe16(v + 20 * i);
        for (int j = 0; j < 9; j++)
            svBr[i].data[j] = sciLe16(v + 20 * i + 2 + 2 * j);
        svBr[i].data[9] = 0;
    }
    if (svBrN && svBr[svBrN - 1].id == 0)
        svBrN--;
    if (svBrN < 2)
        return false;
    return svBuildGnf();
}

// Called at the start of a game: a game with vocab 0 has the parser.
static void sciVocInit(void)
{
    svOn = svValid = false;
    svEvent = 0;
    svPronoun = 0x1000;
    svSynN = 0;
    svParserPtr = 0;
    sciPendSel = sciRetAccAt = -1;
    svParses = svSyntaxFails = svWordFails = svSaids = 0;
    sel_syntaxFail = sciSelFind("syntaxFail");
    sel_wordFail = sciSelFind("wordFail");
    if (sel_claimed == -2)
        sel_claimed = sciSelFind("claimed");
    int vol;
    uint32_t at;
    if (sciVer != 0 || sel_syntaxFail < 0 || !sciFind(SR_VOCAB, 0, &vol, &at) || !sciFind(SR_VOCAB, 900, &vol, &at))
        return;
    if (svMem == NULL)
    {
        if (sciPoolSize < SV_SIZE + 1024u * 1024u)
            return;
        sciPoolSize -= SV_SIZE;
        svMem = sciPool + sciPoolSize;
    }
    svOn = svLoad();
    svParserPtr = sciAllocH(64);
}

// ---------------------------------------------------------------------------
// Words
// ---------------------------------------------------------------------------
static const t_SvWord *svFind(const char *w)
{
    if (svSorted)
    {
        int lo = 0, hi = svWordN - 1;
        while (lo <= hi)
        {
            int mid = (lo + hi) / 2, c = strcmp(svWords[mid].w, w);
            if (c == 0) return &svWords[mid];
            if (c < 0) lo = mid + 1; else hi = mid - 1;
        }
        return NULL;
    }
    for (int i = svWordN - 1; i >= 0; i--)
        if (strcmp(svWords[i].w, w) == 0)
            return &svWords[i];
    return NULL;
}

static bool svLookup(const char *word, t_SvToken *t)
{
    char w[SV_WLEN + 16], w2[SV_WLEN + 16];
    int n = 0;
    for (const char *c = word; *c && n < SV_WLEN + 14; c++)
        if (*c != '-')
            w[n++] = *c;
    w[n] = 0;
    t->n = 0;
    const t_SvWord *d = svFind(w);
    if (d)
    {
        t->m[0].cls = d->cls; t->m[0].grp = d->grp; t->n = 1;
        return true;
    }
    for (int i = 0; i < svSufN; i++)                // SCI0: the first suffix that fits.
    {
        const t_SvSuffix *s = &svSuf[i];
        if (s->altn > n || strcmp(w + n - s->altn, s->alt) != 0)
            continue;
        memcpy(w2, w, (size_t)(n - s->altn));
        strcpy(w2 + n - s->altn, s->ws);
        d = svFind(w2);
        if (d && (d->cls & s->cm))
        {
            t->m[0].cls = (uint16_t)s->rc; t->m[0].grp = d->grp; t->n = 1;
            return true;
        }
    }
    bool num = n > 0;
    for (int i = 0; i < n; i++)
        if (w[i] < '0' || w[i] > '9')
            num = false;
    if (num)
    {
        t->m[0].cls = 0x100; t->m[0].grp = 0xFFD; t->n = 1;
        return true;
    }
    return false;
}

// The sentence as words; false with the word not known in bad.
static bool svTokenize(const char *s, t_SvToken *t, int *nt, char *bad)
{
    char cur[SV_WLEN + 16];
    int n = 0;
    *nt = 0;
    bad[0] = 0;
    for (;;)
    {
        unsigned char c = (unsigned char)*s++;
        if (isalnum(c) || (c == '-' && n) || c >= 0x80)
        {
            if (n < SV_WLEN + 14)
                cur[n++] = (char)tolower(c);
        }
        else if (c == ' ' || c == 0)
        {
            if (n)
            {
                cur[n] = 0;
                if (*nt >= SV_WORDS || !svLookup(cur, &t[*nt]))
                {
                    strncpy(bad, cur, 40);
                    bad[40] = 0;
                    return false;
                }
                (*nt)++;
            }
            n = 0;
        }
        if (c == 0)
            return true;
    }
}

// ---------------------------------------------------------------------------
// The parse tree
// ---------------------------------------------------------------------------
static int svPos;

static t_SvNode *svNode(int i)
{
    if (i >= SV_NODES - 1)
    {
        svFull = true;
        i = SV_NODES - 1;
    }
    return &svPn[i];
}

static void svSetBranch(t_SvNode *n) { n->type = SVN_BRANCH; n->left = n->right = NULL; n->value = 0; }

static int svPareno(int base)
{
    svNode(base)->left = svNode(svPos + 1);
    svSetBranch(svNode(++svPos));
    return svPos;
}

static int svParenc(int paren)
{
    svNode(paren)->right = svNode(++svPos);
    svSetBranch(svNode(svPos));
    return svPos;
}

static int svAppend(int base, int value)
{
    t_SvNode *l = svNode(++svPos);
    svNode(base)->left = l;
    l->type = SVN_LEAF; l->value = value; l->right = l->left = NULL;
    t_SvNode *r = svNode(++svPos);
    svNode(base)->right = r;
    svSetBranch(r);
    return svPos;
}

static int svTerminate(int base, int value, int type)
{
    t_SvNode *b = svNode(base);
    b->type = type; b->value = value; b->right = NULL;
    return svPos;
}

static int svAppendWord(int base, int value)
{
    t_SvNode *b = svNode(base);
    b->type = SVN_WORD; b->value = value;
    b->right = svNode(++svPos);
    svSetBranch(svNode(svPos));
    return svPos;
}

static int svSubexpr(const t_SvRule *rule, int rulepos, int writepos, int depth)
{
    uint32_t token;
    while ((token = rulepos < rule->len ? rule->d[rulepos++] : SV_CPAREN) != SV_CPAREN && !svFull)
    {
        uint32_t next = rulepos < rule->len ? rule->d[rulepos] : SV_CPAREN;
        if (token == SV_OPAREN)
        {
            if (depth > 40)
                return rulepos;
            int w2 = svPareno(writepos);
            rulepos = svSubexpr(rule, rulepos, w2, depth + 1);
            next = rulepos < rule->len ? rule->d[rulepos] : SV_CPAREN;
            if (next != SV_CPAREN)
                writepos = svParenc(writepos);
        }
        else if (token & SV_SLEAF)
            writepos = next == SV_CPAREN ? svTerminate(writepos, (int)(token & 0xFFFF), SVN_LEAF) : svAppend(writepos, (int)(token & 0xFFFF));
        else if (token & SV_SWORD)
            writepos = next == SV_CPAREN ? svTerminate(writepos, (int)(token & 0xFFFF), SVN_WORD) : svAppendWord(writepos, (int)(token & 0xFFFF));
        else
            return rulepos;
    }
    return rulepos;
}

// 0 if the words make a sentence (the tree is made), 1 if not.
static int svParseGnf(const t_SvToken *w, int nw)
{
    t_SvList l[3] = { { svListMem[0], 0 }, { svListMem[1], 0 }, { svListMem[2], 0 } };
    t_SvList *work = &l[0], *red = &l[1], *nx = &l[2];
    svCur = svBase;
    svFull = false;
    for (int i = 0; i < svRuleN; i++)
        if (svRules[i]->id == svBr[0].data[1])
            svAdd(work, svRules[i], false);
    for (int i = 0; i < nw; i++)
    {
        red->n = 0;
        for (int j = 0; j < work->n; j++)
            if (work->r[j]->nsp <= nw - i)
                svAdd(red, svSatisfy(work->r[j], &w[i]), true);
        if (red->n == 0 || svFull)
            return 1;
        if (i + 1 < nw)
        {
            nx->n = 0;
            for (int j = 0; j < red->n; j++)
            {
                const t_SvRule *r = red->r[j];
                if (!r->nsp)
                    continue;
                uint32_t mid = r->d[r->first];
                for (int k = 0; k < svRuleN; k++)
                    if (svRules[k]->id == mid)
                        svAdd(nx, svInsert(r, svRules[k]), true);
            }
            t_SvList *t = work; work = nx; nx = red; red = t;
        }
        else
        {
            t_SvList *t = work; work = red; red = t;
        }
        if (work->n == 0 || svFull)
            return 1;
    }
    svFull = false;
    svSetBranch(&svPn[0]);
    svPn[0].left = &svPn[1];
    svPn[0].right = &svPn[2];
    svPn[1].type = SVN_LEAF; svPn[1].value = 0x141; svPn[1].left = svPn[1].right = NULL;
    svSetBranch(&svPn[2]);
    svPos = 2;
    int temp = svAppend(2, svBr[0].id);
    svSubexpr(work->r[0], 0, temp, 0);
    return svFull ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Matching the scripts' specs (said.cpp)
// ---------------------------------------------------------------------------
#define SV_TOK_COMMA    0xF000
#define SV_TOK_SLASH    0xF200
#define SV_TOK_PARENO   0xF300
#define SV_TOK_PARENC   0xF400
#define SV_TOK_BRACKETO 0xF500
#define SV_TOK_BRACKETC 0xF600
#define SV_TOK_LT       0xF800
#define SV_TOK_GT       0xF900
#define SV_TOK_TERM     0xFF00
#define SV_WORD_NONE    0x0FFE
#define SV_WORD_ANY     0x0FFF
#define SV_SAIDTOKENS   128

static SCI_BIG int svSt[SV_SAIDTOKENS];
static int  svStN, svTok, svTreePos;
static bool svDontClaim;

static t_SvNode *svSaidNext(void)
{
    if (svTreePos >= SV_NODES - 1)
    {
        svFull = true;
        return &svSn[SV_NODES - 1];
    }
    return &svSn[svTreePos++];
}

static t_SvNode *svSLeaf(t_SvNode *p, int v)  { p->type = SVN_LEAF; p->value = v; p->right = NULL; p->left = NULL; return p; }
static t_SvNode *svSWord(t_SvNode *p, int v)  { p->type = SVN_WORD; p->value = v; p->right = NULL; p->left = NULL; return p; }
static t_SvNode *svSBranch(t_SvNode *p, t_SvNode *l, t_SvNode *r) { p->type = SVN_BRANCH; p->left = l; p->right = r; return p; }

static void svAttach(t_SvNode *pos, int major, int minor, t_SvNode *sub)
{
    t_SvNode *a = svSaidNext(), *b = svSaidNext(), *c = svSaidNext(), *d = svSaidNext();
    sub->type = SVN_BRANCH;
    sub->left = svSLeaf(d, minor);
    pos->type = SVN_BRANCH;
    pos->right = svSBranch(a, svSBranch(b, svSLeaf(c, major), sub), NULL);
}

static bool svPSpec(t_SvNode *p);
static bool svPPart2(t_SvNode *p, bool *nonempty);
static bool svPPart3(t_SvNode *p, bool *nonempty);
static bool svPSlash(t_SvNode *p);
static bool svPExpr(t_SvNode *p);
static bool svPRef(t_SvNode *p);
static bool svPComma(t_SvNode *p);
static bool svPList(t_SvNode *p);
static bool svPListEntry(t_SvNode *p);

#define SV_SAVE   int curTok = svTok, curPos = svTreePos; t_SvNode *curRight = p->right
#define SV_BACK   do { svTok = curTok; svTreePos = curPos; p->right = curRight; return false; } while (0)
#define SV_NEW()  svSBranch(svSaidNext(), NULL, NULL)

static bool svPWord(t_SvNode *p)
{
    int t = svSt[svTok];
    if (t & 0x8000)
        return false;
    svTok++;
    p->right = svSWord(svSaidNext(), t);
    return true;
}

static bool svPPartN(t_SvNode *p, bool *nonempty, int major)
{
    SV_SAVE;
    t_SvNode *nn = SV_NEW();
    *nonempty = true;
    if (svPSlash(nn))
    {
        svAttach(p, major, 0x14A, nn);
        return true;
    }
    else if (svSt[svTok] == SV_TOK_BRACKETO)
    {
        svTok++;
        if (svPPartN(nn, nonempty, major) && svSt[svTok] == SV_TOK_BRACKETC)
        {
            svTok++;
            svAttach(p, 0x152, major, nn);
            return true;
        }
    }
    if (svSt[svTok] == SV_TOK_SLASH)
    {
        svTok++;
        *nonempty = false;
        return true;
    }
    SV_BACK;
}

static bool svPPart2(t_SvNode *p, bool *nonempty) { return svPPartN(p, nonempty, 0x142); }
static bool svPPart3(t_SvNode *p, bool *nonempty) { return svPPartN(p, nonempty, 0x143); }

static bool svPSlash(t_SvNode *p)
{
    SV_SAVE;
    if (svSt[svTok] == SV_TOK_SLASH)
    {
        svTok++;
        if (svPExpr(p))
            return true;
    }
    SV_BACK;
}

static bool svPRef(t_SvNode *p)
{
    SV_SAVE;
    t_SvNode *nn = SV_NEW(), *np = p;
    if (svSt[svTok] == SV_TOK_LT)
    {
        svTok++;
        if (svPList(nn))
        {
            svAttach(np, 0x144, 0x14F, nn);
            np = np->right;
            nn = SV_NEW();
            if (svPRef(nn))
                svAttach(np, 0x141, 0x144, nn);
            return true;
        }
    }
    if (svSt[svTok] == SV_TOK_BRACKETO)
    {
        svTok++;
        if (svPRef(nn) && svSt[svTok] == SV_TOK_BRACKETC)
        {
            svTok++;
            svAttach(p, 0x152, 0x144, nn);
            return true;
        }
    }
    SV_BACK;
}

static bool svPComma(t_SvNode *p)
{
    SV_SAVE;
    if (svSt[svTok] == SV_TOK_COMMA)
    {
        svTok++;
        if (svPList(p))
            return true;
    }
    SV_BACK;
}

static bool svPListEntry(t_SvNode *p)
{
    SV_SAVE;
    t_SvNode *nn = SV_NEW();
    if (svSt[svTok] == SV_TOK_BRACKETO)
    {
        svTok++;
        if (svPExpr(nn) && svSt[svTok] == SV_TOK_BRACKETC)
        {
            svTok++;
            svAttach(p, 0x152, 0x14C, nn);
            return true;
        }
    }
    else if (svSt[svTok] == SV_TOK_PARENO)
    {
        svTok++;
        if (svPExpr(nn) && svSt[svTok] == SV_TOK_PARENC)
        {
            svTok++;
            svAttach(p, 0x141, 0x14C, nn);
            return true;
        }
    }
    else if (svPWord(nn))
    {
        svAttach(p, 0x141, 0x153, nn);
        return true;
    }
    SV_BACK;
}

static bool svPList(t_SvNode *p)
{
    SV_SAVE;
    if (svPListEntry(p))
    {
        svPComma(p->right);
        return true;
    }
    SV_BACK;
}

static bool svPExpr(t_SvNode *p)
{
    SV_SAVE;
    t_SvNode *nn = SV_NEW(), *np = p;
    bool ret = false;
    if (svPList(nn))
    {
        ret = true;
        svAttach(np, 0x141, 0x14F, nn);
        np = np->right;
    }
    if (svPRef(np) || ret)
        return true;
    SV_BACK;
}

static bool svPSpec(t_SvNode *p)
{
    SV_SAVE;
    t_SvNode *nn = SV_NEW(), *np = p;
    bool ret = false, nonempty;
    if (svPExpr(nn))
    {
        svAttach(np, 0x141, 0x149, nn);
        np = np->right;
        ret = true;
    }
    if (svPPart2(np, &nonempty))
    {
        ret = true;
        if (nonempty)
            np = np->right;
        if (svPPart3(np, &nonempty) && nonempty)
            np = np->right;
    }
    if (svSt[svTok] == SV_TOK_GT)
    {
        svTok++;
        nn = svSBranch(svSaidNext(), NULL, svSLeaf(svSaidNext(), SV_TOK_GT));
        svAttach(np, 0x14B, SV_TOK_GT, nn);
    }
    if (ret)
        return true;
    SV_BACK;
}

static bool svSaidSpec(const uint8_t *spec, const uint8_t *end)
{
    int item;
    svTok = svStN = 0;
    svFull = false;
    do
    {
        if (spec >= end)
            return false;
        item = *spec++;
        if (item < 0xF0)
        {
            if (spec >= end)
                return false;
            svSt[svStN++] = item << 8 | *spec++;
        }
        else
            svSt[svStN++] = item << 8;
    } while (item != 0xFF && svStN < SV_SAIDTOKENS);
    if (item != 0xFF)
        return false;
    svSBranch(&svSn[0], &svSn[1], &svSn[2]);
    svSLeaf(&svSn[1], 0x141);
    svSBranch(&svSn[2], &svSn[3], NULL);
    svSLeaf(&svSn[3], 0x13F);
    svTreePos = 4;
    if (!svPSpec(&svSn[2]) || svFull || svSt[svTok] != SV_TOK_TERM)
        return false;
    return true;
}

static int svMajor(const t_SvNode *n)
{
    return n && n->type == SVN_BRANCH && n->left && n->left->type == SVN_LEAF ? n->left->value : -1;
}

static int svMinor(const t_SvNode *n)
{
    return n && n->type == SVN_BRANCH && n->right && n->right->type == SVN_BRANCH && n->right->left &&
           n->right->left->type == SVN_LEAF ? n->right->left->value : -1;
}

static bool svIsTerminal(const t_SvNode *n)
{
    return n && n->right && n->right->right && n->right->right->type != SVN_BRANCH;
}

static int svMatch(t_SvNode *parseT, t_SvNode *saidT, int depth);
static int svScanSaid(t_SvNode *parseT, t_SvNode *saidT, bool orType, int depth);
static int svScanParse(t_SvNode *parseT, t_SvNode *saidT, int depth);

static int svMatch(t_SvNode *parseT, t_SvNode *saidT, int depth)
{
    if (depth > 60 || parseT == NULL || saidT == NULL)
        return -1;
    int sMaj = svMajor(saidT), pMaj = svMajor(parseT), sMin = svMinor(saidT);
    bool inParen = sMin == 0x14F || sMin == 0x150, inBracket = sMaj == 0x152;
    int ret;
    if (pMaj != 0x141 && sMaj != 0x141 && sMaj != 0x152 && sMaj != pMaj)
        ret = -1;
    else if (svIsTerminal(saidT) && svIsTerminal(parseT))
    {
        int sv = saidT->right->right->value;
        if (sv == SV_WORD_NONE)
            ret = -1;
        else if (sv == SV_WORD_ANY)
            ret = 1;
        else
        {
            ret = -1;
            for (t_SvNode *t = parseT->right->right; t && t->type != SVN_BRANCH; t = t->right)
                if (t->value == SV_WORD_ANY || t->value == sv)
                {
                    ret = 1;
                    break;
                }
        }
    }
    else if (svIsTerminal(saidT) && !svIsTerminal(parseT))
        ret = (pMaj == 0x141 || pMaj == sMaj) && parseT->right ? svScanParse(parseT->right->right, saidT, depth + 1) : 0;
    else if (svIsTerminal(parseT))
        ret = (sMaj == 0x141 || sMaj == 0x152 || sMaj == pMaj) && saidT->right ? svScanSaid(parseT, saidT->right->right, inParen, depth + 1) : 0;
    else if (sMaj != 0x141 && sMaj != 0x152 && sMaj != pMaj)
        ret = parseT->right ? svScanParse(parseT->right->right, saidT, depth + 1) : 0;
    else
        ret = parseT->right && saidT->right ? svScanSaid(parseT->right->right, saidT->right->right, inParen, depth + 1) : 0;
    if (inBracket && ret == 0)
        ret = 1;
    return ret;
}

static int svScanSaid(t_SvNode *parseT, t_SvNode *saidT, bool orType, int depth)
{
    int ret = 1;
    if (orType && !saidT)
        return 0;
    for (int guard = 0; saidT && guard < SV_NODES; guard++)
    {
        if (saidT->type != SVN_BRANCH || !saidT->left)
            return 0;
        t_SvNode *child = saidT->left;
        if (svMajor(child) != 0x145)
        {
            ret = svScanParse(parseT, child, depth + 1);
            if (!orType && ret != 1)
                break;
            if (orType && ret == 1)
                break;
        }
        saidT = saidT->right;
    }
    return ret;
}

static int svScanParse(t_SvNode *parseT, t_SvNode *saidT, int depth)
{
    if (depth > 60 || saidT == NULL)
        return 0;
    int sMaj = svMajor(saidT), sMin = svMinor(saidT);
    if (sMaj == 0x14B)
    {
        svDontClaim = true;
        return 1;
    }
    bool inParen = sMin == 0x14F || sMin == 0x150, inBracket = sMaj == 0x152;
    int ret;
    if ((sMaj == 0x141 || sMaj == 0x152) && !svIsTerminal(saidT))
        ret = saidT->right ? svScanSaid(parseT, saidT->right->right, inParen, depth + 1) : 0;
    else if (parseT && parseT->left && parseT->left->type == SVN_BRANCH)
    {
        ret = 0;
        int sub = 0;
        for (int guard = 0; parseT && guard < SV_NODES; guard++)
        {
            if (parseT->type != SVN_BRANCH || !parseT->left)
                break;
            t_SvNode *child = parseT->left;
            if (svMajor(child) == sMaj || svMajor(child) == 0x141)
                sub = svMatch(child, saidT, depth + 1);
            if (sub != 0)
                ret = sub;
            if (ret == 1)
                break;
            parseT = parseT->right;
        }
    }
    else
        ret = svMatch(parseT, saidT, depth + 1);
    if (inBracket && ret == 0)
        ret = 1;
    return ret;
}

// ---------------------------------------------------------------------------
// Pronouns: "it" is the last thing named.
// ---------------------------------------------------------------------------
static t_SvNode *svScanMajor(t_SvNode *tree, int major, int depth)
{
    if (tree == NULL || depth > 20)
        return NULL;
    if (svIsTerminal(tree))
        return svMajor(tree) == major ? tree : NULL;
    t_SvNode *p = tree->right;
    for (int guard = 0; p && p->right && guard < SV_NODES; guard++)
    {
        p = p->right;
        if (svMajor(p->left) == major)
            return p->left;
    }
    if (major == 0x141)
        return NULL;
    tree = svScanMajor(tree, 0x141, depth + 1);
    return tree ? svScanMajor(tree, major, depth + 1) : NULL;
}

static void svStorePronoun(void)
{
    t_SvNode *p = svScanMajor(svPn, 0x142, 0);
    for (int guard = 0; p && !svIsTerminal(p) && guard < 20; guard++)
        p = svScanMajor(p, 0x141, 0);
    if (p && svIsTerminal(p))
        svPronoun = (uint16_t)p->right->right->value;
}

// ---------------------------------------------------------------------------
// The kernel calls
// ---------------------------------------------------------------------------
// Parse(string, event): 1 with the event not claimed if it is a sentence; else the game is told
// (syntaxFail, or wordFail with the word not known in the parser's string) and the event claimed.
static uint16_t kParse(int argc, uint16_t argp)
{
    if (!svOn)
        return 0;
    uint16_t str = K(0), ev = K(1);
    static SCI_BIG t_SvToken w[SV_WORDS];
    char bad[48];
    int nw;
    svEvent = ev;
    svValid = false;
    bool ok = svTokenize(sciStr(str), w, &nw, bad);
    if (ok && nw)
    {
        for (int i = 0; i < nw; i++)
            for (int j = 0; j < w[i].n; j++)
            {
                for (int s = 0; s < svSynN; s++)
                    if (w[i].m[j].grp == svSyn[s][0])
                        w[i].m[j].grp = svSyn[s][1];
                if (svPronoun != 0x1000 && (w[i].m[j].cls & (0x08 << 4)))
                {
                    w[i].m[j].cls = 0x10 << 4;
                    w[i].m[j].grp = svPronoun;
                }
            }
        if (svParseGnf(w, nw))
        {
            uint16_t a[2] = { svParserPtr, str };
            sciSet(ev, sel_claimed, 1);
            sciDefer(sciGame, sel_syntaxFail, 2, a);
            svSyntaxFails++;
        }
        else
        {
            svValid = true;
            svParses++;
            svStorePronoun();
            sciSet(ev, sel_claimed, 0);
        }
        return 1;
    }
    sciSet(ev, sel_claimed, 1);
    if (!ok && svParserPtr)
    {
        uint16_t a[2] = { svParserPtr, str };
        bad[40] = 0;
        strcpy(sciStr(svParserPtr), bad);
        sciDefer(sciGame, sel_wordFail, 2, a);
        svWordFails++;
        return 1;
    }
    return 0;
}

// Said(spec): 1 if what was typed matches the spec; the event is claimed unless the spec ends in '>'.
static uint16_t kSaid(int argc, uint16_t argp)
{
    uint16_t spec = K(0);
    if (!svOn || !svValid || !svEvent || spec < SH_FREE || sciGet(svEvent, sel_claimed))
        return 0;
    if (!svSaidSpec(sciHeap + spec, sciHeap + 0x10000))
        return 0;
    svDontClaim = false;
    if (svMatch(svPn, svSn, 0) != 1)
        return 0;
    if (!svDontClaim)
        sciSet(svEvent, sel_claimed, 1);
    svSaids++;
    return 1;
}

// SetSynonyms(regions): the synonyms of the scripts of the objects in the list (block 9 of each).
static uint16_t kSetSynonyms(int argc, uint16_t argp)
{
    if (!svOn || sciV11)
        return sciAcc;
    svSynN = 0;
    uint16_t l = sciGet(K(0), sel_elements);
    for (uint16_t n = l >= SH_FREE ? sciW(l) : 0, c = 0; n && c < 200; c++, n = sciW((uint16_t)(n + LN_NEXT)))
    {
        t_SciScript *s = sciScriptNum((int16_t)sciGet(sciW((uint16_t)(n + LN_VAL)), sel_number));
        if (s == NULL)
            continue;
        const uint8_t *P = sciImg + s->img;
        for (uint32_t at = sciScr0; at + 4 <= s->size; )
        {
            uint16_t type = sciLe16(P + at), size = sciLe16(P + at + 2);
            if (type == 0 || size < 4)
                break;
            if (type == 9)
                for (uint32_t e = at + 4; e + 4 <= at + size && svSynN < SV_SYN; e += 4)
                {
                    svSyn[svSynN][0] = sciLe16(P + e);
                    svSyn[svSynN][1] = sciLe16(P + e + 2);
                    svSynN++;
                }
            at += size;
        }
    }
    return sciAcc;
}
