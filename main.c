/*
 * main.c — BOMBERMAN single-player para Zybo Z7 (Cortex-A9, bare-metal, VGA)
 *
 * CONTROLES (4 botoes da placa):
 *   BTN0 = CIMA | BTN1 = BAIXO | BTN2 = ESQUERDA | BTN3 = DIREITA
 *   BOMBA  = apertar um par OPOSTO ao mesmo tempo: ESQ+DIR (BTN2+BTN3)
 *            ou CIMA+BAIXO (BTN0+BTN1). Como direcoes opostas se cancelam,
 *            o "aperto duplo" nunca acontece por engano ao andar.
 *   Nas telas de titulo / fim de jogo, qualquer botao avanca.
 *
 * REGRAS:
 *   - Arena em grade 20x14, com borda solida e pilares fixos nas celulas
 *     pares (estilo Bomberman classico). Blocos macios (destrutiveis) preenchem
 *     o resto, deixando o canto inicial livre.
 *   - Bomba: pavio ~2.5s, explode em cruz com alcance = poder de fogo atual.
 *     A explosao para em parede solida e destroi 1 bloco macio por braco.
 *     Atinge outra bomba -> detona em cadeia.
 *   - Power-ups escondidos sob blocos: FOGO (+alcance), BOMBA (+1 simultanea),
 *     VELOCIDADE (anda mais rapido).
 *   - Inimigos vagam pela arena; encostar mata o jogador. Pegos pela explosao,
 *     morrem (pontos). Limpar todos -> proximo nivel (mais inimigos).
 *   - 3 vidas. Pontos: bloco 10, power-up 50, inimigo 100.
 */

#include <string.h>
#include "video.h"

#ifndef HOST_TEST
#include "xparameters.h"
#include "xgpio.h"
#include "xtime_l.h"
#include "xil_printf.h"
#endif

#ifndef BTNS_DEVICE_ID
#define BTNS_DEVICE_ID XPAR_AXI_GPIO_0_DEVICE_ID
#endif

/* ----------------------------- grade ----------------------------- */
#define TILE     32
#define HUD_H    32
#define FIELD_Y  HUD_H
#define GC       20            /* colunas da grade */
#define GR       14            /* linhas da grade  */

#define MAX_BOMBS   12
#define MAX_ENEMIES 8
#define MAX_PART    64

#define BOMB_FUSE   150        /* frames ate explodir (~2.5s) */
#define FLAME_TIME  32         /* duracao da chama (~0.5s)    */
#define PLAYER_MOVE 6          /* frames por celula (jogador) */
#define ENEMY_MOVE  16         /* frames por celula (inimigo) */
#define INVULN_TIME 100

/* botoes */
#define B_UP    0x1
#define B_DOWN  0x2
#define B_LEFT  0x4
#define B_RIGHT 0x8

/* tipos de celula */
enum { T_EMPTY, T_SOLID, T_SOFT };
/* power-ups */
enum { PU_NONE, PU_FIRE, PU_BOMB, PU_SPEED };
/* estados */
enum { ST_TITLE, ST_PLAY, ST_DYING, ST_CLEAR, ST_GAMEOVER };
/* direcoes */
enum { D_UP, D_DOWN, D_LEFT, D_RIGHT };
static const int DX[4] = { 0, 0, -1, 1 };
static const int DY[4] = { -1, 1, 0, 0 };

/* ----------------------------- paleta ----------------------------- */
#define C_HUD_BG    RGB(24, 18, 40)
#define C_HUD_LINE  RGB(255, 196, 64)
#define C_TEXT      RGB(238, 240, 255)
#define C_ACCENT    RGB(255, 214, 92)
#define C_TITLE     RGB(120, 220, 255)

#define C_FLOOR_A   RGB(46, 122, 66)
#define C_FLOOR_B   RGB(40, 110, 60)
#define C_SOLID     RGB(120, 132, 150)
#define C_SOLID_HI  RGB(176, 188, 204)
#define C_SOLID_LO  RGB(70, 80, 96)
#define C_SOFT      RGB(176, 110, 64)
#define C_SOFT_HI   RGB(210, 150, 96)
#define C_SOFT_LO   RGB(120, 70, 40)

#define C_PLAYER    RGB(244, 250, 255)
#define C_PLAYER_HM RGB(72, 150, 255)
#define C_PLAYER_HL RGB(150, 200, 255)
#define C_EYE       RGB(30, 36, 60)

#define C_BOMB      RGB(34, 36, 46)
#define C_BOMB_HI   RGB(96, 100, 120)
#define C_FUSE      RGB(255, 180, 60)
#define C_SPARK     RGB(255, 244, 180)

#define C_FLAME_C   RGB(255, 255, 220)
#define C_FLAME_M   RGB(255, 176, 48)
#define C_FLAME_O   RGB(232, 72, 30)

#define C_PU_FIRE   RGB(255, 96, 48)
#define C_PU_BOMB   RGB(80, 200, 255)
#define C_PU_SPEED  RGB(120, 255, 140)

static const u32 ENEMY_COL[4] = {
    RGB(232, 84, 110), RGB(180, 120, 240),
    RGB(255, 150, 60), RGB(90, 200, 200)
};
static const u32 ENEMY_DARK[4] = {
    RGB(150, 40, 64), RGB(110, 64, 160),
    RGB(170, 90, 30), RGB(40, 120, 120)
};

/* ----------------------------- tipos ----------------------------- */
typedef struct {
    u8  active, moving;
    s8  dir;
    s16 gx, gy;       /* celula logica (destino enquanto desliza) */
    s16 fx, fy;       /* celula de origem da animacao */
    s16 t;            /* progresso 0..move_frames */
} Mob;

typedef struct {
    u8 active;
    s16 gx, gy, timer, power;
} Bomb;

typedef struct {
    u8 active, life;
    s16 x, y;
    s8  vx, vy;
    u32 color;
} Part;

/* ----------------------------- estado ----------------------------- */
#ifndef HOST_TEST
static XGpio btns;
#endif
static u32   bgbuf[FRAME_PIXELS] __attribute__((aligned(64)));

static u8   map[GR][GC];
static u8   pu_hidden[GR][GC];   /* power-up sob o bloco macio */
static u8   pu_floor[GR][GC];    /* power-up revelado no chao   */
static u8   flame[GR][GC];       /* frames restantes de chama   */

static Bomb bombs[MAX_BOMBS];
static Mob  enemies[MAX_ENEMIES];
static Part parts[MAX_PART];
static Mob  player;

static int  max_bombs, fire_power, speed_lvl;
static int  score, lives, level;
static int  state, state_timer, intro_timer, invuln;
static int  frame, prev_btn;
static u32  rng;

static int read_buttons_raw(void);

/* ----------------------------- util ----------------------------- */
static u32 rnd(void)
{
    rng = rng * 1664525u + 1013904223u;
    return rng >> 8;
}

static void num2str(char *d, int v, int w)
{
    int i;
    if (v < 0) v = 0;
    d[w] = '\0';
    for (i = w - 1; i >= 0; i--) { d[i] = (char)('0' + v % 10); v /= 10; }
}

static int player_move_frames(void)
{
    int f = PLAYER_MOVE - speed_lvl;   /* mais rapido com velocidade */
    return f < 3 ? 3 : f;
}

static int in_grid(int gx, int gy)
{
    return gx >= 0 && gx < GC && gy >= 0 && gy < GR;
}

static int cell_cx(int gx) { return gx * TILE + TILE / 2; }
static int cell_cy(int gy) { return FIELD_Y + gy * TILE + TILE / 2; }

static int bomb_at(int gx, int gy)
{
    int i;
    for (i = 0; i < MAX_BOMBS; i++)
        if (bombs[i].active && bombs[i].gx == gx && bombs[i].gy == gy)
            return i;
    return -1;
}

/* celula bloqueia movimento? (bomba conta como bloqueio) */
static int cell_blocked(int gx, int gy)
{
    if (!in_grid(gx, gy))
        return 1;
    if (map[gy][gx] != T_EMPTY)
        return 1;
    if (bomb_at(gx, gy) >= 0)
        return 1;
    return 0;
}

/* ----------------------------- particulas ----------------------------- */
static void spawn_burst(int x, int y, u32 color, int n)
{
    int i, made = 0;
    for (i = 0; i < MAX_PART && made < n; i++) {
        if (parts[i].active) continue;
        parts[i].active = 1;
        parts[i].x = (s16)x;
        parts[i].y = (s16)y;
        parts[i].vx = (s8)(rnd() % 7) - 3;
        parts[i].vy = (s8)(rnd() % 7) - 4;
        parts[i].life = (u8)(12 + rnd() % 16);
        parts[i].color = color;
        made++;
    }
}

static void update_particles(void)
{
    int i;
    for (i = 0; i < MAX_PART; i++) {
        if (!parts[i].active) continue;
        parts[i].x = (s16)(parts[i].x + parts[i].vx);
        parts[i].y = (s16)(parts[i].y + parts[i].vy);
        if (parts[i].life) parts[i].life--;
        if (!parts[i].life || parts[i].y < HUD_H || parts[i].y >= VID_H)
            parts[i].active = 0;
    }
}

/* ----------------------------- geracao de nivel ----------------------------- */
static int is_pillar(int gx, int gy)
{
    return (gx % 2 == 0) && (gy % 2 == 0);
}

static int is_border(int gx, int gy)
{
    return gx == 0 || gy == 0 || gx == GC - 1 || gy == GR - 1;
}

static int is_safe_start(int gx, int gy)
{
    /* canto do jogador (1,1) e vizinhos imediatos ficam livres */
    return (gx == 1 && gy == 1) || (gx == 2 && gy == 1) || (gx == 1 && gy == 2);
}

static void place_enemies(int count)
{
    static const int sx[6] = { GC - 2, GC - 2, 1,      GC / 2, 3,      GC - 4 };
    static const int sy[6] = { GR - 2, 1,      GR - 2, GR - 2, 1,      GR - 2 };
    int i;
    memset(enemies, 0, sizeof(enemies));
    if (count > MAX_ENEMIES) count = MAX_ENEMIES;
    for (i = 0; i < count; i++) {
        int gx = sx[i % 6], gy = sy[i % 6];
        /* limpa a celula e os vizinhos para o inimigo nao nascer preso */
        int d;
        map[gy][gx] = T_EMPTY;
        for (d = 0; d < 4; d++) {
            int nx = gx + DX[d], ny = gy + DY[d];
            if (in_grid(nx, ny) && !is_border(nx, ny) && !is_pillar(nx, ny))
                map[ny][nx] = T_EMPTY;
        }
        enemies[i].active = 1;
        enemies[i].gx = (s16)gx; enemies[i].gy = (s16)gy;
        enemies[i].fx = (s16)gx; enemies[i].fy = (s16)gy;
        enemies[i].dir = (s8)(rnd() % 4);
        enemies[i].t = 0; enemies[i].moving = 0;
    }
}

static void generate_level(void)
{
    int gx, gy;
    memset(map, 0, sizeof(map));
    memset(pu_hidden, 0, sizeof(pu_hidden));
    memset(pu_floor, 0, sizeof(pu_floor));
    memset(flame, 0, sizeof(flame));
    memset(bombs, 0, sizeof(bombs));

    for (gy = 0; gy < GR; gy++) {
        for (gx = 0; gx < GC; gx++) {
            if (is_border(gx, gy) || is_pillar(gx, gy)) {
                map[gy][gx] = T_SOLID;
            } else if (!is_safe_start(gx, gy) && (rnd() % 100) < 76) {
                map[gy][gx] = T_SOFT;
                if ((rnd() % 100) < 24) {
                    int r = rnd() % 3;
                    pu_hidden[gy][gx] = (u8)(r == 0 ? PU_FIRE :
                                             r == 1 ? PU_BOMB : PU_SPEED);
                }
            }
        }
    }

    player.gx = 1; player.gy = 1;
    player.fx = 1; player.fy = 1;
    player.dir = D_DOWN; player.moving = 0; player.t = 0; player.active = 1;

    place_enemies(2 + level);
    intro_timer = 80;
}

static void new_game(void)
{
    score = 0; lives = 3; level = 1;
    max_bombs = 1; fire_power = 1; speed_lvl = 0;
    invuln = 0;
    memset(parts, 0, sizeof(parts));
    generate_level();
    state = ST_PLAY;
}

/* ----------------------------- bombas / explosao ----------------------------- */
static int active_bomb_count(void)
{
    int i, n = 0;
    for (i = 0; i < MAX_BOMBS; i++)
        if (bombs[i].active) n++;
    return n;
}

static void try_place_bomb(void)
{
    int i;
    if (active_bomb_count() >= max_bombs)
        return;
    if (bomb_at(player.gx, player.gy) >= 0)
        return;
    for (i = 0; i < MAX_BOMBS; i++) {
        if (bombs[i].active) continue;
        bombs[i].active = 1;
        bombs[i].gx = player.gx;
        bombs[i].gy = player.gy;
        bombs[i].timer = BOMB_FUSE;
        bombs[i].power = (s16)fire_power;
        return;
    }
}

static void destroy_soft(int gx, int gy)
{
    map[gy][gx] = T_EMPTY;
    score += 10;
    if (pu_hidden[gy][gx]) {
        pu_floor[gy][gx] = pu_hidden[gy][gx];
        pu_hidden[gy][gx] = 0;
    }
    spawn_burst(cell_cx(gx), cell_cy(gy), C_SOFT_HI, 8);
}

static void explode_bomb(int idx)
{
    int power = bombs[idx].power;
    int bx = bombs[idx].gx, by = bombs[idx].gy;
    int d, r, other;

    bombs[idx].active = 0;
    flame[by][bx] = FLAME_TIME;
    spawn_burst(cell_cx(bx), cell_cy(by), C_FLAME_M, 10);

    for (d = 0; d < 4; d++) {
        for (r = 1; r <= power; r++) {
            int tx = bx + DX[d] * r, ty = by + DY[d] * r;
            if (!in_grid(tx, ty) || map[ty][tx] == T_SOLID)
                break;
            if (map[ty][tx] == T_SOFT) {
                flame[ty][tx] = FLAME_TIME;
                destroy_soft(tx, ty);
                break;
            }
            flame[ty][tx] = FLAME_TIME;
            other = bomb_at(tx, ty);
            if (other >= 0 && bombs[other].active) {
                bombs[other].timer = 0;   /* cadeia: detona na sequencia */
                break;
            }
        }
    }
}

static void update_bombs(void)
{
    int i;
    for (i = 0; i < MAX_BOMBS; i++) {
        if (!bombs[i].active) continue;
        if (bombs[i].timer > 0) bombs[i].timer--;
        if (bombs[i].timer <= 0) explode_bomb(i);
    }
}

static void update_flames(void)
{
    int gx, gy;
    for (gy = 0; gy < GR; gy++)
        for (gx = 0; gx < GC; gx++)
            if (flame[gy][gx]) flame[gy][gx]--;
}

/* ----------------------------- jogador ----------------------------- */
static void collect_powerup(void)
{
    int gx = player.gx, gy = player.gy;
    if (!pu_floor[gy][gx]) return;
    switch (pu_floor[gy][gx]) {
    case PU_FIRE:  if (fire_power < 8) fire_power++;        break;
    case PU_BOMB:  if (max_bombs < MAX_BOMBS) max_bombs++;  break;
    case PU_SPEED: if (speed_lvl < 3) speed_lvl++;          break;
    }
    pu_floor[gy][gx] = 0;
    score += 50;
    spawn_burst(cell_cx(gx), cell_cy(gy), C_PU_SPEED, 8);
}

static void update_player(int b, int bomb_edge)
{
    int dir = -1;

    if (bomb_edge)
        try_place_bomb();

    if (player.moving) {
        player.t++;
        if (player.t >= player_move_frames()) {
            player.moving = 0;
            player.fx = player.gx;
            player.fy = player.gy;
            collect_powerup();
        }
        return;
    }

    /* eixo unico, sem diagonal: horizontal tem prioridade */
    if ((b & B_LEFT) && !(b & B_RIGHT))      dir = D_LEFT;
    else if ((b & B_RIGHT) && !(b & B_LEFT)) dir = D_RIGHT;
    else if ((b & B_UP) && !(b & B_DOWN))    dir = D_UP;
    else if ((b & B_DOWN) && !(b & B_UP))    dir = D_DOWN;

    if (dir < 0)
        return;

    player.dir = (s8)dir;
    {
        int nx = player.gx + DX[dir], ny = player.gy + DY[dir];
        if (!cell_blocked(nx, ny)) {
            player.fx = player.gx; player.fy = player.gy;
            player.gx = (s16)nx;   player.gy = (s16)ny;
            player.t = 0; player.moving = 1;
        }
    }
}

/* ----------------------------- inimigos ----------------------------- */
static void update_enemy(Mob *e)
{
    if (!e->active) return;

    if (e->moving) {
        e->t++;
        if (e->t >= ENEMY_MOVE) {
            e->moving = 0;
            e->fx = e->gx;
            e->fy = e->gy;
        }
        return;
    }

    /* decide direcao: tende a seguir reto; senao escolhe aleatoria valida */
    {
        int order[4], i, n = 0, chosen = -1;
        int keep = (rnd() % 100) < 70;
        if (keep) {
            int nx = e->gx + DX[e->dir], ny = e->gy + DY[e->dir];
            if (!cell_blocked(nx, ny)) chosen = e->dir;
        }
        if (chosen < 0) {
            for (i = 0; i < 4; i++) order[i] = i;
            for (i = 3; i > 0; i--) {           /* embaralha */
                int j = rnd() % (i + 1), tmp = order[i];
                order[i] = order[j]; order[j] = tmp;
            }
            for (i = 0; i < 4; i++) {
                int d = order[i];
                int nx = e->gx + DX[d], ny = e->gy + DY[d];
                if (!cell_blocked(nx, ny)) { chosen = d; break; }
            }
            (void)n;
        }
        if (chosen < 0)
            return;                              /* preso: espera */
        e->dir = (s8)chosen;
        e->fx = e->gx; e->fy = e->gy;
        e->gx = (s16)(e->gx + DX[chosen]);
        e->gy = (s16)(e->gy + DY[chosen]);
        e->t = 0; e->moving = 1;
    }
}

static int enemies_alive(void)
{
    int i, n = 0;
    for (i = 0; i < MAX_ENEMIES; i++)
        if (enemies[i].active) n++;
    return n;
}

/* posicao em pixels (centro) com interpolacao */
static void mob_pixel(const Mob *m, int move_frames, int *px, int *py)
{
    int cx0 = cell_cx(m->fx), cy0 = cell_cy(m->fy);
    int cx1 = cell_cx(m->gx), cy1 = cell_cy(m->gy);
    if (m->moving && move_frames > 0) {
        *px = cx0 + (cx1 - cx0) * m->t / move_frames;
        *py = cy0 + (cy1 - cy0) * m->t / move_frames;
    } else {
        *px = cx1; *py = cy1;
    }
}

/* celula sob a chama mata? checa celula logica e a de origem (se deslizando) */
static int mob_in_flame(const Mob *m)
{
    if (flame[m->gy][m->gx]) return 1;
    if (m->moving && flame[m->fy][m->fx]) return 1;
    return 0;
}

static void check_enemy_flames(void)
{
    int i, px, py;
    for (i = 0; i < MAX_ENEMIES; i++) {
        if (!enemies[i].active) continue;
        if (mob_in_flame(&enemies[i])) {
            mob_pixel(&enemies[i], ENEMY_MOVE, &px, &py);
            spawn_burst(px, py, ENEMY_COL[i & 3], 14);
            enemies[i].active = 0;
            score += 100;
        }
    }
}

static int player_touches_enemy(void)
{
    int i, ppx, ppy, ex, ey, dx, dy;
    mob_pixel(&player, player_move_frames(), &ppx, &ppy);
    for (i = 0; i < MAX_ENEMIES; i++) {
        if (!enemies[i].active) continue;
        mob_pixel(&enemies[i], ENEMY_MOVE, &ex, &ey);
        dx = ex - ppx; if (dx < 0) dx = -dx;
        dy = ey - ppy; if (dy < 0) dy = -dy;
        if (dx < 22 && dy < 22) return 1;
    }
    return 0;
}

static void player_dies(void)
{
    int px, py;
    mob_pixel(&player, player_move_frames(), &px, &py);
    spawn_burst(px, py, C_PLAYER_HM, 22);
    spawn_burst(px, py, C_FLAME_M, 12);
    lives--;
    state = (lives > 0) ? ST_DYING : ST_GAMEOVER;
    state_timer = 70;
}

/* ----------------------------- fundo ----------------------------- */
static void build_background(void)
{
    int x, y, gx, gy;
    /* gradiente suave de fundo (cobre tudo, inclusive sob a arena) */
    for (y = 0; y < VID_H; y++) {
        u8 r = (u8)(20 + (y * 16) / VID_H);
        u8 g = (u8)(24 + (y * 20) / VID_H);
        u8 bl = (u8)(40 + (y * 30) / VID_H);
        u32 c = RGB(r, g, bl);
        for (x = 0; x < VID_W; x++)
            bgbuf[y * VID_W + x] = c;
    }
    /* piso quadriculado da arena */
    for (gy = 0; gy < GR; gy++) {
        for (gx = 0; gx < GC; gx++) {
            u32 c = ((gx + gy) & 1) ? C_FLOOR_A : C_FLOOR_B;
            int px = gx * TILE, py = FIELD_Y + gy * TILE, ix, iy;
            for (iy = 0; iy < TILE; iy++) {
                u32 *row = &bgbuf[(py + iy) * VID_W + px];
                for (ix = 0; ix < TILE; ix++)
                    row[ix] = c;
            }
        }
    }
}

/* ----------------------------- desenho de tiles ----------------------------- */
static void draw_solid(int px, int py)
{
    v_rect(px + 1, py + 1, TILE - 2, TILE - 2, C_SOLID);
    v_rect(px + 1, py + 1, TILE - 2, 3, C_SOLID_HI);
    v_rect(px + 1, py + 1, 3, TILE - 2, C_SOLID_HI);
    v_rect(px + 1, py + TILE - 4, TILE - 2, 3, C_SOLID_LO);
    v_rect(px + TILE - 4, py + 1, 3, TILE - 2, C_SOLID_LO);
}

static void draw_soft(int px, int py)
{
    int by;
    v_rect(px + 1, py + 1, TILE - 2, TILE - 2, C_SOFT);
    /* fiadas de tijolo deslocadas */
    for (by = 0; by < TILE - 2; by += 8) {
        int off = ((by / 8) & 1) ? 8 : 0;
        v_rect(px + 1, py + 1 + by, TILE - 2, 1, C_SOFT_LO);
        v_rect(px + 1 + off, py + 1 + by, 1, 8, C_SOFT_LO);
        v_rect(px + 1 + off + 16 > px + TILE - 2 ? px + TILE - 2 : px + 1 + off + 16,
               py + 1 + by, 1, 8, C_SOFT_LO);
    }
    v_rect(px + 2, py + 2, TILE - 6, 2, C_SOFT_HI);
}

static void draw_powerup(int px, int py, int type)
{
    int cx = px + TILE / 2, cy = py + TILE / 2;
    u32 c = (type == PU_FIRE) ? C_PU_FIRE :
            (type == PU_BOMB) ? C_PU_BOMB : C_PU_SPEED;
    int pulse = ((frame >> 3) & 1) ? 2 : 0;
    v_rect(px + 5, py + 5, TILE - 10, TILE - 10, RGB(20, 20, 30));
    v_frame(px + 5, py + 5, TILE - 10, TILE - 10, 2, c);
    if (type == PU_FIRE) {
        v_circle(cx, cy + 2, 5 + pulse, c);
        v_rect(cx - 1, cy - 6, 3, 6, c);
    } else if (type == PU_BOMB) {
        v_circle(cx, cy + 1, 5 + pulse, c);
        v_rect(cx, cy - 7, 2, 4, C_FUSE);
    } else {
        v_text(cx - 3, cy - 3, 1, c, "S");
        v_rect(cx - 5, cy + 3, 10, 2, c);
    }
}

static void draw_bomb(const Bomb *bm)
{
    int cx = cell_cx(bm->gx), cy = cell_cy(bm->gy);
    int pulse = (bm->timer / 8) & 1;     /* "respira" mais rapido no fim */
    int near = bm->timer < 40 ? ((frame >> 1) & 1) : pulse;
    int r = near ? 12 : 11;
    v_circle(cx, cy + 1, r, C_BOMB);
    v_circle(cx - 3, cy - 2, 3, C_BOMB_HI);          /* brilho */
    v_rect(cx - 1, cy - r - 3, 2, 4, RGB(90, 70, 40)); /* pavio */
    if ((frame >> 1) & 1)
        v_circle(cx, cy - r - 4, 2, C_SPARK);        /* faisca */
    else
        v_circle(cx, cy - r - 4, 2, C_FUSE);
}

static void draw_flame_cell(int gx, int gy)
{
    int px = gx * TILE, py = FIELD_Y + gy * TILE;
    int cx = px + TILE / 2, cy = py + TILE / 2;
    int wob = ((frame >> 2) & 1) ? 1 : 0;
    /* nucleo */
    v_rect(px + 4, py + 4, TILE - 8, TILE - 8, C_FLAME_O);
    v_rect(px + 7, py + 7, TILE - 14, TILE - 14, C_FLAME_M);
    v_circle(cx, cy, 5 + wob, C_FLAME_C);
    /* conecta com bracos vizinhos para formar a cruz */
    if (in_grid(gx, gy - 1) && flame[gy - 1][gx])
        v_rect(px + 9, py - 1, TILE - 18, 14, C_FLAME_M);
    if (in_grid(gx, gy + 1) && flame[gy + 1][gx])
        v_rect(px + 9, py + TILE - 13, TILE - 18, 14, C_FLAME_M);
    if (in_grid(gx - 1, gy) && flame[gy][gx - 1])
        v_rect(px - 1, py + 9, 14, TILE - 18, C_FLAME_M);
    if (in_grid(gx + 1, gy) && flame[gy][gx + 1])
        v_rect(px + TILE - 13, py + 9, 14, TILE - 18, C_FLAME_M);
}

static void draw_player(void)
{
    int px, py;
    int blink = (state == ST_DYING) || (invuln > 0 && ((frame >> 2) & 1));
    if (blink && ((frame >> 1) & 1))
        return;
    mob_pixel(&player, player_move_frames(), &px, &py);

    v_rect(px - 8, py + 4, 16, 9, C_PLAYER);          /* corpo */
    v_rect(px - 8, py + 10, 5, 4, C_PLAYER_HM);       /* pes */
    v_rect(px + 3, py + 10, 5, 4, C_PLAYER_HM);
    v_circle(px, py - 3, 8, C_PLAYER_HM);             /* capacete */
    v_circle(px, py - 3, 6, C_PLAYER_HL);
    v_rect(px - 7, py - 2, 14, 4, C_PLAYER);          /* visor */
    /* olhos viram conforme a direcao */
    {
        int ox = (player.dir == D_LEFT) ? -3 : (player.dir == D_RIGHT) ? 1 : -2;
        v_rect(px + ox, py - 1, 2, 3, C_EYE);
        v_rect(px + ox + 4, py - 1, 2, 3, C_EYE);
    }
}

static void draw_enemy(const Mob *e, int idx)
{
    int px, py, ox;
    if (!e->active) return;
    mob_pixel(e, ENEMY_MOVE, &px, &py);
    ox = ((frame >> 3) & 1) ? 1 : -1;                /* balanca */
    v_circle(px, py + 1, 10, ENEMY_DARK[idx & 3]);
    v_circle(px, py, 9, ENEMY_COL[idx & 3]);
    v_rect(px - 9, py + 7, 4, 4, ENEMY_DARK[idx & 3]);/* "patinhas" */
    v_rect(px + 5, py + 7, 4, 4, ENEMY_DARK[idx & 3]);
    v_circle(px - 3 + ox, py - 2, 3, C_PLAYER);       /* olhos */
    v_circle(px + 3 + ox, py - 2, 3, C_PLAYER);
    v_rect(px - 4 + ox, py - 2, 2, 2, C_EYE);
    v_rect(px + 2 + ox, py - 2, 2, 2, C_EYE);
}

static void draw_particles(void)
{
    int i;
    for (i = 0; i < MAX_PART; i++) {
        u32 c;
        if (!parts[i].active) continue;
        c = parts[i].color;
        if (parts[i].life < 6) c = (c >> 1) & 0x7F7F7F;
        v_rect(parts[i].x, parts[i].y, 3, 3, c);
    }
}

/* ----------------------------- HUD e telas ----------------------------- */
static void draw_icon_life(int x, int y)
{
    v_circle(x + 6, y + 6, 6, C_PLAYER_HM);
    v_rect(x + 1, y + 6, 12, 5, C_PLAYER);
}

static void draw_hud(void)
{
    char num[8];
    int i;

    v_rect(0, 0, VID_W, HUD_H - 2, C_HUD_BG);
    v_rect(0, HUD_H - 2, VID_W, 2, C_HUD_LINE);

    v_text(8, 9, 2, C_TEXT, "VIDAS");
    for (i = 0; i < lives && i < 5; i++)
        draw_icon_life(72 + i * 16, 8);

    v_text(168, 9, 2, C_TEXT, "BOMBA");
    num2str(num, max_bombs, 1);
    v_text(232, 9, 2, C_ACCENT, num);

    v_text(258, 9, 2, C_TEXT, "FOGO");
    num2str(num, fire_power, 1);
    v_text(310, 9, 2, C_ACCENT, num);

    v_text(340, 9, 2, C_TEXT, "NIVEL");
    num2str(num, level, 2);
    v_text(404, 9, 2, C_ACCENT, num);

    num2str(num, score, 6);
    v_text(VID_W - 8 - v_text_width(2, num), 9, 2, C_ACCENT, num);
}

static void draw_center(int y, int scale, u32 color, const char *s)
{
    v_text((VID_W - v_text_width(scale, s)) / 2, y, scale, color, s);
}

static void draw_title_bomb(int cx, int cy)
{
    v_circle(cx, cy + 2, 22, C_BOMB);
    v_circle(cx - 7, cy - 5, 6, C_BOMB_HI);
    v_rect(cx - 2, cy - 30, 4, 8, RGB(90, 70, 40));
    if ((frame >> 1) & 1)
        v_circle(cx, cy - 32, 4, C_SPARK);
    else
        v_circle(cx, cy - 32, 4, C_FUSE);
}

static void render(void)
{
    int gx, gy, i;
    memcpy(video_backbuffer(), bgbuf, FRAME_BYTES);

    if (state == ST_TITLE) {
        draw_center(96, 6, C_ACCENT, "BOMBERMAN");
        draw_title_bomb(VID_W / 2, 220);
        if ((frame >> 4) & 1)
            draw_center(300, 2, C_TEXT, "APERTE UM BOTAO");
        draw_center(360, 1, C_TITLE,
                    "BTN0 CIMA  BTN1 BAIXO  BTN2 ESQ  BTN3 DIR");
        draw_center(380, 1, C_TITLE,
                    "BOMBA: ESQ+DIR OU CIMA+BAIXO JUNTOS");
        return;
    }

    /* arena: tiles e power-ups no chao */
    for (gy = 0; gy < GR; gy++) {
        for (gx = 0; gx < GC; gx++) {
            int px = gx * TILE, py = FIELD_Y + gy * TILE;
            if (map[gy][gx] == T_SOLID)      draw_solid(px, py);
            else if (map[gy][gx] == T_SOFT)  draw_soft(px, py);
            else if (pu_floor[gy][gx])       draw_powerup(px, py, pu_floor[gy][gx]);
        }
    }
    for (i = 0; i < MAX_BOMBS; i++)
        if (bombs[i].active) draw_bomb(&bombs[i]);
    for (gy = 0; gy < GR; gy++)
        for (gx = 0; gx < GC; gx++)
            if (flame[gy][gx]) draw_flame_cell(gx, gy);

    if (state != ST_DYING || ((frame >> 1) & 1) == 0)
        draw_player();
    for (i = 0; i < MAX_ENEMIES; i++)
        draw_enemy(&enemies[i], i);
    draw_particles();
    draw_hud();

    if (intro_timer > 0 && state == ST_PLAY) {
        char num[4];
        num2str(num, level, 2);
        draw_center(200, 4, C_TITLE, "NIVEL");
        v_text(VID_W / 2 - 24, 244, 4, C_ACCENT, num);
    }
    if (state == ST_CLEAR) {
        v_rect(120, 200, 400, 80, C_HUD_BG);
        v_frame(120, 200, 400, 80, 3, C_HUD_LINE);
        draw_center(224, 3, C_TITLE, "NIVEL COMPLETO");
    }
    if (state == ST_GAMEOVER) {
        char num[8];
        v_rect(150, 168, 340, 140, C_HUD_BG);
        v_frame(150, 168, 340, 140, 3, C_HUD_LINE);
        draw_center(188, 4, RGB(255, 96, 80), "FIM DE JOGO");
        num2str(num, score, 6);
        draw_center(238, 2, C_ACCENT, num);
        if ((frame >> 4) & 1)
            draw_center(272, 1, C_TEXT, "APERTE UM BOTAO");
    }
}

/* ----------------------------- update / FSM ----------------------------- */
static void play_step(int b, int bomb_edge)
{
    int i;

    if (intro_timer > 0)
        intro_timer--;

    update_player(b, bomb_edge);
    for (i = 0; i < MAX_ENEMIES; i++)
        update_enemy(&enemies[i]);
    update_bombs();
    check_enemy_flames();
    update_flames();
    update_particles();
    if (invuln > 0) invuln--;

    if (invuln == 0 && state == ST_PLAY) {
        if (mob_in_flame(&player) || player_touches_enemy()) {
            player_dies();
            return;
        }
    }
    if (enemies_alive() == 0) {
        state = ST_CLEAR;
        state_timer = 70;
    }
}

static void game_update(void)
{
    int b = read_buttons_raw();
    int pressed = b & ~prev_btn;
    int bomb_edge;
    int chord = ((b & B_LEFT) && (b & B_RIGHT)) ||
                ((b & B_UP) && (b & B_DOWN));
    int prev_chord = ((prev_btn & B_LEFT) && (prev_btn & B_RIGHT)) ||
                     ((prev_btn & B_UP) && (prev_btn & B_DOWN));
    bomb_edge = chord && !prev_chord;
    prev_btn = b;

    switch (state) {
    case ST_TITLE:
        if (pressed) new_game();
        break;

    case ST_PLAY:
        play_step(b, bomb_edge);
        break;

    case ST_DYING:
        update_bombs();
        update_flames();
        update_particles();
        if (--state_timer <= 0) {
            player.gx = 1; player.gy = 1;
            player.fx = 1; player.fy = 1;
            player.moving = 0; player.t = 0; player.dir = D_DOWN;
            invuln = INVULN_TIME;
            state = ST_PLAY;
        }
        break;

    case ST_CLEAR:
        update_particles();
        if (--state_timer <= 0) {
            level++;
            generate_level();
            invuln = INVULN_TIME / 2;
            state = ST_PLAY;
        }
        break;

    case ST_GAMEOVER:
        update_particles();
        if (pressed) state = ST_TITLE;
        break;
    }
}

/* ----------------------------- leitura de botoes ----------------------------- */
#ifndef HOST_TEST
static int read_buttons_raw(void)
{
    return XGpio_DiscreteRead(&btns, 1) & 0xF;
}
#else
int host_buttons(void);
static int read_buttons_raw(void) { return host_buttons() & 0xF; }
#endif

/* ----------------------------- main ----------------------------- */
#ifndef HOST_TEST
int main(void)
{
    XTime t;

    xil_printf("\r\nBOMBERMAN - Zybo Z7 (VGA)\r\n");

    if (XGpio_Initialize(&btns, BTNS_DEVICE_ID) != XST_SUCCESS) {
        xil_printf("ERRO: GPIO dos botoes\r\n");
        return -1;
    }
    XGpio_SetDataDirection(&btns, 1, 0xF);

    XTime_GetTime(&t);
    rng = (u32)t | 1;

    build_background();

    if (video_init() != XST_SUCCESS) {
        xil_printf("ERRO: video_init (VDMA)\r\n");
        return -1;
    }
    xil_printf("Video OK: 640x480@60 (VGA Pmod)\r\n");

    state = ST_TITLE;
    prev_btn = 0xF;   /* evita pular o titulo com botao preso */

    while (1) {
        frame++;
        game_update();
        render();
        video_flip();
        video_wait_frame();
    }
    return 0;
}
#else
/* ---- driver de teste no host (sem hardware): exercita a logica ---- */
#include <SDL2/SDL.h>

static int g_btn = 0;
int host_buttons(void) { return g_btn; }

int main(void)
{
    int running = 1;
    SDL_Event event;

    rng = 12345u;
    build_background();
    video_init();
    state = ST_TITLE;
    prev_btn = 0xF;

    while (running) {
        frame++;
        
        /* Processa fila de eventos do PC (teclado e fechar janela) */
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT) {
                running = 0;
            } else if (event.type == SDL_KEYDOWN || event.type == SDL_KEYUP) {
                int is_down = (event.type == SDL_KEYDOWN);
                int mask = 0;
                
                /* Mapeia as setas do PC para os bits dos botoes da Zybo */
                switch (event.key.keysym.sym) {
                    case SDLK_UP:    mask = B_UP;    break;
                    case SDLK_DOWN:  mask = B_DOWN;  break;
                    case SDLK_LEFT:  mask = B_LEFT;  break;
                    case SDLK_RIGHT: mask = B_RIGHT; break;
                }
                
                if (is_down) g_btn |= mask;
                else         g_btn &= ~mask;
            }
        }

        game_update();
        render();
        video_flip();
        video_wait_frame();
    }
    
    SDL_Quit();
    return 0;
}
#endif
