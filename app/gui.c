/* Event Atlas desktop log explorer. */
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "raylib.h"
#include "../index/query.h"
#include "../common/gen.h"

#define SIGMA 32
#define EPS 16
#define MAXN 10000000u
#define FONTS "/usr/share/fonts/truetype/dejavu/"
typedef struct { uint64_t t; uint8_t ty; } Rec;
/* ts sorted, ty[i] = type of record i, n = 0 when nothing is loaded */
typedef struct {
    uint64_t *ts;
    uint8_t *ty;
    size_t n;
    EventIndex ix;
    uint64_t type_count[SIGMA];
} Data;
static int by_time(const void *a, const void *b)
{
    uint64_t x = ((const Rec *)a)->t, y = ((const Rec *)b)->t;
    return (x > y) - (x < y);
}

static const char *clock_str(uint64_t t)
{
    static char buf[4][48];
    static int k;
    char *b = buf[k++ & 3];
    snprintf(b, sizeof buf[0], "%02u:%02u", (unsigned)(t/3600%24), (unsigned)(t/60%60));
    return b;
}

/* DejaVu on Linux, Arial/Courier on macOS, raylib's default as a last resort. */
#ifdef __APPLE__
static const char *font_path(const char *file)
{
    if (!strcmp(file, "DejaVuSans.ttf"))
        return "/System/Library/Fonts/Supplemental/Arial Unicode.ttf";
    if (!strcmp(file, "DejaVuSans-Bold.ttf"))
        return "/System/Library/Fonts/Supplemental/Arial Bold.ttf";
    if (!strcmp(file, "DejaVuSansMono.ttf"))
        return "/System/Library/Fonts/Supplemental/Courier New.ttf";
    return NULL;
}
#endif

static Font font(const char *file, int size)
{
    Font f = {0};
#ifdef __APPLE__
    const char *path = font_path(file);
    if (path)
        f = LoadFontEx(path, size, NULL, 0);
#else
    const char *paths[] = {
        TextFormat(FONTS "%s", file),
        TextFormat("vendor/fonts/%s", file),
    };
    for (size_t i = 0; i < sizeof paths / sizeof paths[0]; i++) {
        f = LoadFontEx(paths[i], size, NULL, 0);
        if (IsFontValid(f))
            break;
    }
#endif
    if (!IsFontValid(f))
        return GetFontDefault();
    SetTextureFilter(f.texture, TEXTURE_FILTER_BILINEAR);
    return f;
}

#define PAPER GetColor(0xF6F4EDFF)
#define INK GetColor(0x193B35FF)
#define MUTED GetColor(0x526C63FF)
#define ACCENT GetColor(0xCAE97DFF)
#define RULE GetColor(0xD4DBCEFF)

static Font regular, bold;
static char status[1152];
static void label(Font f, const char *s, int x, int y, int size, Color color)
{
    DrawTextEx(f,s,(Vector2){x,y},size,0.3f,color);
}

static bool button(int x,int y,int w,const char *s,bool active)
{
    Rectangle r = {x,y,w,34};
    bool over = CheckCollisionPointRec(GetMousePosition(),r);
    DrawRectangleRounded(r,0.35f,8,active ? INK : over ? ACCENT : GetColor(0xE5E9DEFF));
    label(regular,s,x+12,y+8,16,active ? WHITE : INK);
    return over && IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
}

/* Manual fields use one 24-hour clock. File imports also accept Unix seconds. */
static bool parse_clock(const char **cursor,uint64_t *value)
{
    const char *p=*cursor;
    if (strlen(p)<5 || p[2]!=':' || !isdigit((unsigned char)p[0]) ||
        !isdigit((unsigned char)p[1]) || !isdigit((unsigned char)p[3]) ||
        !isdigit((unsigned char)p[4])) return false;
    unsigned h=(p[0]-'0')*10+p[1]-'0', m=(p[3]-'0')*10+p[4]-'0';
    if (h>=24 || m>=60) return false;
    *value=h*3600+m*60;
    *cursor=p+5;
    return true;
}

static bool integer(const char *s,uint64_t max,uint64_t *value)
{
    if (!*s || s[strspn(s,"0123456789")]) return false;
    errno=0;
    *value=strtoull(s,NULL,10);
    return !errno && *value<=max;
}

static void field(int x,int y,int w,const char *caption,char buf[512],int id,int focus)
{
    label(regular,caption,x,y,16,MUTED);
    Rectangle box={x,y+22,w,36};
    DrawRectangleRec(box,WHITE);
    DrawRectangleLinesEx(box,focus==id ? 2 : 1,focus==id ? INK : RULE);
    if (focus==id) {
        size_t n=strlen(buf);
        if ((IsKeyPressed(KEY_BACKSPACE)||IsKeyPressedRepeat(KEY_BACKSPACE)) && n) buf[--n]=0;
        for (int c;(c=GetCharPressed());) {
            if (c>=32 && c<127 && n<511) { buf[n++]=(char)c; buf[n]=0; }
        }
    }
    const char *visible=buf;
    while (*visible && MeasureTextEx(regular,visible,17,0.3f).x>w-22) visible++;
    label(regular,TextFormat("%s%s",visible,focus==id?"|":""),x+8,y+30,17,INK);
}

static bool dataset(Data *d, const char *path, unsigned seed, size_t generated, const char *manual)
{
    Rec *records = NULL;
    size_t n = 0, cap = 0;
    if (manual) {
        char copy[512];
        snprintf(copy,sizeof copy,"%s",manual);
        records=malloc(sizeof *records * (strlen(copy)+1));
        if (!records) return false;
        for (char *entry=strtok(copy,",;"); entry; entry=strtok(NULL,",;")) {
            const char *p=entry+strspn(entry," \t");
            uint64_t t,type;
            if (!parse_clock(&p,&t) || !isspace((unsigned char)*p)) goto invalid;
            p+=strspn(p," \t");
            char *end=entry+strlen(entry);
            while (end>p && isspace((unsigned char)end[-1])) *--end=0;
            if (!integer(p,SIGMA-1,&type)) goto invalid;
            records[n++]=(Rec){t,(uint8_t)type};
        }
        if (!n) goto invalid;
        qsort(records,n,sizeof *records,by_time);
    } else if (path) {
        FILE *file = fopen(path,"r");
        if (!file) { snprintf(status,sizeof status,"Could not open the log file."); return false; }
        char line[256];
        bool valid = true;
        while (fgets(line,sizeof line,file)) {
            char *p = line + strspn(line," \t\r\n");
            if (!*p || *p=='#') continue;
            uint64_t t;
            unsigned type;
            char extra;
            const char *after=p;
            bool clock=parse_clock(&after,&t);
            if (clock ? (!isspace((unsigned char)*after) || sscanf(after,"%u %c",&type,&extra)!=1 || type>=SIGMA || n==MAXN) :
                (!isdigit((unsigned char)*p) || sscanf(p,"%" SCNu64 " %u %c",&t,&type,&extra)!=2 || type>=SIGMA || n==MAXN)) {
                valid=false; break;
            }
            if (n==cap) {
                cap=cap ? cap*2 : 1024;
                Rec *grown=realloc(records,cap*sizeof *records);
                if (!grown) { valid=false; break; }
                records=grown;
            }
            records[n++]=(Rec){t,type};
        }
        valid=valid && !ferror(file) && n>0;
        fclose(file);
        if (!valid) { free(records); snprintf(status,sizeof status,"Import failed. Use timestamp and type (0-31) on each line."); return false; }
        qsort(records,n,sizeof *records,by_time);
    } else n=generated;
    Data next={.n=n,.ts=malloc(n*sizeof *next.ts),.ty=malloc(n)};
    if (!next.ts || !next.ty) {
        free(records); free(next.ts); free(next.ty);
        snprintf(status,sizeof status,"Insufficient memory to open dataset.");
        return false;
    }
    if (records) {
        for (size_t i=0;i<n;i++) { next.ts[i]=records[i].t; next.ty[i]=records[i].ty; }
        free(records);
    } else gen_events(n,seed,next.ty,next.ts);
    next.ix=ev_build(next.ts,next.ty,n,SIGMA,EPS);
    if (d->n) ev_free(&d->ix);
    free(d->ts); free(d->ty);
    *d=next;
    status[0]=0;
    return true;
invalid:
    free(records);
    snprintf(status,sizeof status,"Enter events as HH:MM type, separated by commas. Types range from 0 to 31.");
    return false;
}

int main(void)
{
    SetConfigFlags(FLAG_MSAA_4X_HINT | FLAG_WINDOW_HIGHDPI);
    InitWindow(1000,690,"Event Atlas | Log explorer");
    SetTargetFPS(60);
    regular=font("DejaVuSans.ttf",36);
    bold=font("DejaVuSans-Bold.ttf",48);
    const char *sample=FileExists("data/loghub/bgl_records.txt") ? "data/loghub/bgl_records.txt" : "../data/loghub/bgl_records.txt";
    Data d={0};
    int source=0, window=0, selected=0;
    unsigned seed=42;
    if (!dataset(&d,sample,seed,8000,NULL)) {
        source=1;
        if (!dataset(&d,NULL,seed,8000,NULL)) { CloseWindow(); return 1; }
    }
    bool workspace=false;
    int focus=-1;
    size_t page=0;
    char values[9][512]={"09:30 3, 08:15 1, 09:00 3","8000","42","../data/loghub/bgl_records.txt","1","00:00","23:59","0","31"};
    while (!WindowShouldClose()) {
        if (IsFileDropped()) {
            FilePathList files=LoadDroppedFiles();
            if (files.count && dataset(&d,files.paths[0],seed,8000,NULL)) { source=2; page=0; }
            UnloadDroppedFiles(files);
        }
        BeginDrawing();
        ClearBackground(PAPER);
        DrawRectangle(0,0,1000,62,INK);
        for (int i=0;i<4;i++) DrawRectangle(30+i*7,35-i*4,4,10+i*4,ACCENT);
        label(bold,"Event Atlas",72,17,26,WHITE);
        label(regular,"Machine log explorer",800,22,16,ACCENT);
        if (button(417,14,110,"Overview",!workspace)) workspace=false;
        if (button(538,14,160,"Data & queries",workspace)) workspace=true;
        if (workspace) {
            label(bold,"Data & queries",30,80,34,INK);
            const char *titles[]={"Manual log  /  HH:MM type, separated by commas","Event count","Seed","Log file path","Log day (1 = first UTC day)","Start (HH:MM)","End (HH:MM)","From type","To type"};
            const int xs[]={30,30,162,30,30,30,166,299,427}, ys[]={132,205,205,278,355,428,428,428,428};
            const int widths[]={515,120,120,515,170,124,124,116,118};
            if (IsKeyPressed(KEY_TAB)) focus=(focus+1)%9;
            for (int i=0;i<9;i++) {
                if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) &&
                    CheckCollisionPointRec(GetMousePosition(),(Rectangle){xs[i],ys[i]+22,widths[i],36})) focus=i;
                field(xs[i],ys[i],widths[i],titles[i],values[i],i,focus);
            }
            if (button(555,155,140,"Load my events",true) && dataset(&d,NULL,0,0,values[0])) { source=3; page=0; }
            if (button(304,228,145,"Generate",false)) {
                uint64_t n,k;
                if (!integer(values[1],MAXN,&n) || !n || !integer(values[2],UINT32_MAX,&k))
                    snprintf(status,sizeof status,"Enter 1 to %u events and an unsigned 32-bit seed.",MAXN);
                else if (dataset(&d,NULL,(unsigned)k,n,NULL)) { source=1; page=0; }
            }
            if (button(555,301,140,"Load file",false) && dataset(&d,values[3],0,0,NULL)) { source=2; page=0; }
            label(regular,TextFormat("%zu events loaded",d.n),232,391,17,MUTED);
            bool count=button(30,511,145,"Count events",true);
            bool find=button(189,511,160,"Find first event",false);
            if (count || find) {
                uint64_t day,a,b,x,y;
                const char *start=values[5], *end=values[6];
                uint64_t firstday=d.ts[0]/86400, lastday=d.ts[d.n-1]/86400;
                if (!integer(values[4],lastday-firstday+1,&day) || !day)
                    snprintf(status,sizeof status,"Choose a log day from 1 to %" PRIu64 ".",lastday-firstday+1);
                else if (!parse_clock(&start,&a) || *start || !integer(values[7],31,&x) ||
                    (count && (!parse_clock(&end,&b) || *end || a>b || !integer(values[8],31,&y) || x>y)))
                    snprintf(status,sizeof status,"Use HH:MM (00:00-23:59) and ordered time and type ranges (0-31).");
                else {
                    uint64_t base=(firstday+(day-1))*86400, t;
                    if (a>UINT64_MAX-base) snprintf(status,sizeof status,"No events in that window.");
                    else if (count) {
                        uint64_t until=b+59>UINT64_MAX-base ? UINT64_MAX : base+b+59;
                        size_t hits=count_types_in_time(&d.ix,x,y,base+a,until);
                        size_t scanned=0;
                        for (size_t i=0;i<d.n;i++)
                            scanned+=d.ts[i]>=base+a && d.ts[i]<=until && d.ty[i]>=x && d.ty[i]<=y;
                        snprintf(status,sizeof status,"Day %" PRIu64 "   %s to %s   /   Index: %zu   /   Scan: %zu",day,values[5],values[6],hits,scanned);
                    } else if (first_after(&d.ix,x,base+a,&t))
                        snprintf(status,sizeof status,"First type %" PRIu64 " event: day %" PRIu64 ", %s.",x,t/86400-firstday+1,clock_str(t));
                    else snprintf(status,sizeof status,"No matching event at or after that time.");
                }
            }
            label(bold,"Event records",718,134,24,INK);
            label(regular,"Day       Time       Type",718,178,17,MUTED);
            for (size_t i=page;i<d.n && i<page+12;i++)
                label(regular,TextFormat("%llu",(unsigned long long)(d.ts[i]/86400-d.ts[0]/86400+1)),718,212+(i-page)*23,16,INK),
                label(regular,clock_str(d.ts[i]),797,212+(i-page)*23,16,INK),
                label(regular,TextFormat("%u",d.ty[i]),889,212+(i-page)*23,16,INK);
            if (button(718,510,94,"Previous",false) && page>=12) page-=12;
            if (button(824,510,82,"Next",false) && page+12<d.n) page+=12;
            label(regular,status,30,604,17,INK);
            EndDrawing();
            continue;
        }
        label(bold,"Event overview",30,81,42,INK);
        const char *sources[]={"Loghub / BGL sample","Generated event stream","Imported log file","Manually entered log"};
        label(regular,sources[source],32,137,18,MUTED);
        if (button(704,100,116,"BGL sample",source==0) && dataset(&d,sample,seed,8000,NULL)) { source=0; page=0; }
        if (button(830,100,140,"Generate log",false) && dataset(&d,NULL,++seed,8000,NULL)) { source=1; page=0; }
        const char *windows[]={"Full log","Last hour","Last day"};
        for (int i=0;i<3;i++)
            if (button(30+i*103,180,95,windows[i],window==i)) window=i;
        uint64_t end=d.ts[d.n-1], span=window==1 ? 3600 : 86400;
        uint64_t start=window && end>span ? end-span : 0;
        if (start<d.ts[0]) start=d.ts[0];
        size_t counts[SIGMA], peak=1,total=0,active=0;
        for (int i=0;i<SIGMA;i++) {
            counts[i]=count_in_time(&d.ix,i,start,end);
            if (counts[i]>peak) peak=counts[i];
            total+=counts[i];
            active+=counts[i]>0;
        }
        DrawRectangleRounded((Rectangle){30,236,940,293},0.07f,8,WHITE);
        label(bold,"Events by type",52,254,25,INK);
        label(regular,TextFormat("%zu events   /   %zu active types",total,active),52,290,16,MUTED);
        label(regular,TextFormat("Peak: %zu",peak),842,264,16,MUTED);
        for (int i=0;i<4;i++) DrawLine(55,330+i*50,947,330+i*50,RULE);
        for (int i=0;i<SIGMA;i++) {
            int x=55+i*28;
            bool hover=CheckCollisionPointRec(GetMousePosition(),(Rectangle){x,326,28,180});
            if (hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) selected=i;
            int h=(int)(150.0*counts[i]/peak);
            DrawRectangle(x+3,480-h,19,h,selected==i ? GetColor(0xD66C43FF) : hover ? MUTED : INK);
            if (i%4==0 || i==selected) label(regular,TextFormat("%02d",i),x+2,486,14,MUTED);
        }
        DrawRectangleRounded((Rectangle){30,545,940,85},0.16f,8,INK);
        label(regular,"Selected event type",52,558,15,ACCENT);
        label(bold,TextFormat("Type %02d",selected),52,582,28,WHITE);
        label(regular,"Occurrences in window",308,558,15,ACCENT);
        label(bold,TextFormat("%zu",counts[selected]),308,582,28,WHITE);
        uint64_t first;
        bool found=first_after(&d.ix,selected,start,&first);
        label(regular,"First occurrence in window",580,558,15,ACCENT);
        label(bold,found ? clock_str(first) : "No events",580,585,21,WHITE);
        label(regular,status[0] ? status : "Select a bar to inspect an event type.   /   Drop a log file to open it.",32,650,16,MUTED);
        EndDrawing();
    }
    ev_free(&d.ix); free(d.ts); free(d.ty);
    CloseWindow();
    return 0;
}
