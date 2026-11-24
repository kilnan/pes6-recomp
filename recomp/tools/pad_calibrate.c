// Pad calibration for recomp/play.sh (session 37). Opens a small raylib window, finds the first joystick GLFW sees,
// asks for each PS2 control in turn, records which raw GLFW element moves (button bN, hat hH.M, axis aN / +aN / -aN,
// inverted aN~), and writes:
//   - the SDL_GameControllerDB line for this controller to recomp/gamepad_mappings.txt (play.sh loads it), the old file
//     kept as .bak;
//   - a report (raw elements per step, everything else that moved at the same time, what raylib's current mapping
//     reported, the axes at rest) to work/runs/padcal.txt.
// Then a 20-second check with the new mapping: the PS2 buttons as the game would see them, and how many presses each
// physical press produced (a "double input" shows up as 2).
// Keys: Space = skip a control the pad does not have, Backspace = redo the previous step, Esc = quit without writing.
// Build and run: recomp/pad_calibrate.sh
#include "raylib.h"
#include <GLFW/glfw3.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
    const char *sdl;    // SDL_GameControllerDB field
    const char *prompt; // what to press
    int kind;           // 0 = button/hat (or a trigger axis), 1 = stick axis (push in the negative direction)
} Step;

static const Step kSteps[] = {
    {"a", "press CROSS (bottom face button, A on the Nimbus)", 0},
    {"b", "press CIRCLE (right face button, B)", 0},
    {"x", "press SQUARE (left face button, X)", 0},
    {"y", "press TRIANGLE (top face button, Y)", 0},
    {"leftshoulder", "press L1 (left shoulder)", 0},
    {"rightshoulder", "press R1 (right shoulder)", 0},
    {"lefttrigger", "pull L2 (left trigger) all the way", 0},
    {"righttrigger", "pull R2 (right trigger) all the way", 0},
    {"start", "press START (menu button)", 0},
    {"back", "press SELECT (back/options button) - Space if there is none", 0},
    {"guide", "press the HOME/guide button - Space to skip", 0},
    {"leftstick", "click the LEFT stick (L3) - Space if it cannot be clicked", 0},
    {"rightstick", "click the RIGHT stick (R3) - Space if it cannot be clicked", 0},
    {"dpup", "press D-pad UP", 0},
    {"dpdown", "press D-pad DOWN", 0},
    {"dpleft", "press D-pad LEFT", 0},
    {"dpright", "press D-pad RIGHT", 0},
    {"leftx", "push the LEFT stick fully LEFT and hold", 1},
    {"lefty", "push the LEFT stick fully UP and hold", 1},
    {"rightx", "push the RIGHT stick fully LEFT and hold", 1},
    {"righty", "push the RIGHT stick fully UP and hold", 1},
};
#define NSTEPS ((int)(sizeof(kSteps) / sizeof(kSteps[0])))
#define MAXB 64
#define MAXA 16
#define MAXH 4

typedef struct
{
    unsigned char b[MAXB];
    float a[MAXA];
    unsigned char h[MAXH];
    int nb, na, nh;
} Raw;

static void readRaw(int jid, Raw *r)
{
    memset(r, 0, sizeof(*r));
    const unsigned char *b = glfwGetJoystickButtons(jid, &r->nb);
    const float *a = glfwGetJoystickAxes(jid, &r->na);
    const unsigned char *h = glfwGetJoystickHats(jid, &r->nh);
    if (r->nb > MAXB) r->nb = MAXB;
    if (r->na > MAXA) r->na = MAXA;
    if (r->nh > MAXH) r->nh = MAXH;
    if (b) memcpy(r->b, b, (size_t)r->nb);
    if (a) memcpy(r->a, a, sizeof(float) * (size_t)r->na);
    if (h) memcpy(r->h, h, (size_t)r->nh);
}

static const char *raylibButtonName(int b)
{
    static const char *n[] = {"UNKNOWN", "LEFT_FACE_UP", "LEFT_FACE_RIGHT", "LEFT_FACE_DOWN", "LEFT_FACE_LEFT",
                              "RIGHT_FACE_UP", "RIGHT_FACE_RIGHT", "RIGHT_FACE_DOWN", "RIGHT_FACE_LEFT", "LEFT_TRIGGER_1",
                              "LEFT_TRIGGER_2", "RIGHT_TRIGGER_1", "RIGHT_TRIGGER_2", "MIDDLE_LEFT", "MIDDLE", "MIDDLE_RIGHT",
                              "LEFT_THUMB", "RIGHT_THUMB"};
    return (b >= 0 && b < (int)(sizeof(n) / sizeof(n[0]))) ? n[b] : "?";
}

int main(int argc, char **argv)
{
    const char *root = argc > 1 ? argv[1] : ".";
    char mapPath[1024], reportPath[1024], bakPath[1100];
    snprintf(mapPath, sizeof mapPath, "%s/recomp/gamepad_mappings.txt", root);
    snprintf(reportPath, sizeof reportPath, "%s/work/runs/padcal.txt", root);
    snprintf(bakPath, sizeof bakPath, "%s.bak", mapPath);

    SetTraceLogLevel(LOG_WARNING);
    InitWindow(760, 300, "PES6 pad calibration");
    SetTargetFPS(60);
    FILE *rep = fopen(reportPath, "w");
    if (!rep)
    {
        fprintf(stderr, "cannot write %s\n", reportPath);
        CloseWindow();
        return 1;
    }

    // wait for a joystick
    int jid = -1;
    while (!WindowShouldClose() && jid < 0)
    {
        for (int i = 0; i <= GLFW_JOYSTICK_LAST && jid < 0; ++i)
            if (glfwJoystickPresent(i))
                jid = i;
        BeginDrawing();
        ClearBackground(RAYWHITE);
        DrawText("No controller seen by GLFW yet: connect / wake up the pad (press a button).", 20, 20, 18, DARKGRAY);
        EndDrawing();
    }
    if (jid < 0)
    {
        CloseWindow();
        return 1;
    }
    const char *jname = glfwGetJoystickName(jid);
    const char *guid = glfwGetJoystickGUID(jid);
    Raw rest;
    readRaw(jid, &rest);
    fprintf(rep, "joystick %d: \"%s\" guid %s buttons=%d axes=%d hats=%d\n", jid, jname ? jname : "?", guid ? guid : "?",
            rest.nb, rest.na, rest.nh);
    fprintf(rep, "GLFW gamepad mapping before calibration: %s (%s)\n", glfwJoystickIsGamepad(jid) ? "yes" : "NO",
            glfwJoystickIsGamepad(jid) ? glfwGetGamepadName(jid) : "-");
    printf("%s", "pad: ");
    printf("\"%s\" guid %s, GLFW mapping: %s\n", jname ? jname : "?", guid ? guid : "?",
           glfwJoystickIsGamepad(jid) ? glfwGetGamepadName(jid) : "none");

    // axes at rest: average over ~1 s (touch nothing)
    float restSum[MAXA] = {0};
    int restN = 0;
    double t0 = GetTime();
    while (!WindowShouldClose() && GetTime() - t0 < 1.5)
    {
        Raw r;
        readRaw(jid, &r);
        for (int i = 0; i < r.na; ++i) restSum[i] += r.a[i];
        ++restN;
        BeginDrawing();
        ClearBackground(RAYWHITE);
        DrawText(TextFormat("Found \"%s\". Don't touch the pad for a moment...", jname ? jname : "?"), 20, 20, 18, DARKGRAY);
        EndDrawing();
    }
    float restA[MAXA] = {0};
    fprintf(rep, "axes at rest:");
    for (int i = 0; i < rest.na; ++i)
    {
        restA[i] = restN ? restSum[i] / (float)restN : 0.0f;
        fprintf(rep, " a%d=%.3f", i, restA[i]);
    }
    fprintf(rep, "\n");

    char result[NSTEPS][32];
    char extra[NSTEPS][160];
    char mapped[NSTEPS][96];
    memset(result, 0, sizeof result);
    memset(extra, 0, sizeof extra);
    memset(mapped, 0, sizeof mapped);
    int step = 0;
    int quit = 0;
    while (step < NSTEPS && !quit)
    {
        // wait until everything is back at rest
        for (;;)
        {
            if (WindowShouldClose()) { quit = 1; break; }
            Raw r;
            readRaw(jid, &r);
            int busy = 0;
            for (int i = 0; i < r.nb; ++i) busy |= r.b[i];
            for (int i = 0; i < r.nh; ++i) busy |= r.h[i];
            for (int i = 0; i < r.na; ++i) busy |= fabsf(r.a[i] - restA[i]) > 0.35f;
            BeginDrawing();
            ClearBackground(RAYWHITE);
            DrawText(TextFormat("Step %d/%d", step + 1, NSTEPS), 20, 20, 20, GRAY);
            DrawText(busy ? "release everything..." : "ok", 20, 60, 22, busy ? MAROON : DARKGREEN);
            EndDrawing();
            if (!busy) break;
        }
        if (quit) break;
        // wait for the requested control
        const Step *s = &kSteps[step];
        printf("step %d/%d: %s\n", step + 1, NSTEPS, s->prompt);
        fflush(stdout);
        int done = 0, skipped = 0, back = 0;
        Raw r;
        while (!done)
        {
            if (WindowShouldClose()) { quit = 1; break; }
            readRaw(jid, &r);
            if (IsKeyPressed(KEY_SPACE)) { skipped = 1; done = 1; break; }
            if (IsKeyPressed(KEY_BACKSPACE) && step > 0) { back = 1; done = 1; break; }
            int bestAxis = -1;
            float bestDev = 0.0f;
            for (int i = 0; i < r.na; ++i)
            {
                const float d = r.a[i] - restA[i];
                if (fabsf(d) > bestDev) { bestDev = fabsf(d); bestAxis = i; }
            }
            int btn = -1, hat = -1;
            for (int i = 0; i < r.nb && btn < 0; ++i) if (r.b[i]) btn = i;
            for (int i = 0; i < r.nh && hat < 0; ++i) if (r.h[i]) hat = i;
            if (s->kind == 0)
            {
                // hats first: GLFW also lists each hat as 4 extra buttons after the real ones
                if (hat >= 0) { snprintf(result[step], 32, "h%d.%d", hat, r.h[hat]); done = 1; }
                else if (btn >= 0) { snprintf(result[step], 32, "b%d", btn); done = 1; }
                else if (bestAxis >= 0 && bestDev > 0.6f)
                {
                    // trigger: an axis resting at -1 that goes to +1 is a full axis; one resting at 0 is a half axis
                    const float v = r.a[bestAxis];
                    if (restA[bestAxis] < -0.5f) snprintf(result[step], 32, "a%d", bestAxis);
                    else snprintf(result[step], 32, "%sa%d", v > restA[bestAxis] ? "+" : "-", bestAxis);
                    done = 1;
                }
            }
            else if (bestAxis >= 0 && bestDev > 0.6f)
            {
                // the prompt pushes towards negative (left / up): a positive reading means the axis is inverted
                snprintf(result[step], 32, "a%d%s", bestAxis, r.a[bestAxis] > restA[bestAxis] ? "~" : "");
                done = 1;
            }
            BeginDrawing();
            ClearBackground(RAYWHITE);
            DrawText(TextFormat("Step %d/%d", step + 1, NSTEPS), 20, 20, 20, GRAY);
            DrawText(s->prompt, 20, 60, 22, BLACK);
            DrawText("Space = the pad has no such control   Backspace = redo previous   Esc = quit", 20, 250, 16, GRAY);
            EndDrawing();
        }
        if (quit) break;
        if (back) { --step; continue; }
        if (skipped)
        {
            result[step][0] = 0;
            printf("  skipped\n");
            ++step;
            continue;
        }
        // everything else that moved at the same moment (e.g. a D-pad reported both as a hat and as buttons), and
        // what raylib's current mapping says
        double tEnd = GetTime() + 0.25;
        char others[160] = "";
        int lastRay = 0;
        while (GetTime() < tEnd && !WindowShouldClose())
        {
            readRaw(jid, &r);
            const int rb = GetGamepadButtonPressed();
            if (rb != 0) lastRay = rb;
            BeginDrawing();
            ClearBackground(RAYWHITE);
            DrawText(TextFormat("got %s", result[step]), 20, 60, 22, DARKGREEN);
            EndDrawing();
        }
        for (int i = 0; i < r.nb; ++i)
            if (r.b[i])
            {
                char e[16];
                snprintf(e, sizeof e, "b%d", i);
                if (strcmp(e, result[step]) && strlen(others) < 140) { strcat(others, " "); strcat(others, e); }
            }
        for (int i = 0; i < r.nh; ++i)
            if (r.h[i])
            {
                char e[16];
                snprintf(e, sizeof e, "h%d.%d", i, r.h[i]);
                if (strcmp(e, result[step]) && strlen(others) < 140) { strcat(others, " "); strcat(others, e); }
            }
        for (int i = 0; i < r.na; ++i)
            if (fabsf(r.a[i] - restA[i]) > 0.5f)
            {
                char e[24];
                snprintf(e, sizeof e, "a%d=%.2f", i, r.a[i]);
                if (!strstr(result[step], TextFormat("a%d", i)) && strlen(others) < 140) { strcat(others, " "); strcat(others, e); }
            }
        snprintf(extra[step], sizeof extra[step], "%s", others);
        snprintf(mapped[step], sizeof mapped[step], "%s", lastRay ? raylibButtonName(lastRay) : "-");
        printf("  -> %s%s%s (raylib with the old mapping: %s)\n", result[step], others[0] ? "   also moving:" : "", others,
               mapped[step]);
        ++step;
    }
    if (quit)
    {
        fprintf(rep, "quit before the end: nothing written to %s\n", mapPath);
        fclose(rep);
        CloseWindow();
        printf("quit: nothing written\n");
        return 1;
    }

    // the SDL_GameControllerDB line
    char line[2048];
    char name[128];
    snprintf(name, sizeof name, "%s", jname ? jname : "Gamepad");
    for (char *c = name; *c; ++c) if (*c == ',') *c = ' ';
    snprintf(line, sizeof line, "%s,%s,", guid ? guid : "", name);
    for (int i = 0; i < NSTEPS; ++i)
        if (result[i][0])
        {
            strcat(line, kSteps[i].sdl);
            strcat(line, ":");
            strcat(line, result[i]);
            strcat(line, ",");
        }
#if defined(__APPLE__)
    strcat(line, "platform:Mac OS X,");
#elif defined(_WIN32)
    strcat(line, "platform:Windows,");
#else
    strcat(line, "platform:Linux,");
#endif
    for (int i = 0; i < NSTEPS; ++i)
        fprintf(rep, "%-14s %-8s also:%-30s raylib(old mapping): %s\n", kSteps[i].sdl, result[i][0] ? result[i] : "(none)",
                extra[i][0] ? extra[i] : " -", mapped[i][0] ? mapped[i] : "-");
    fprintf(rep, "mapping: %s\n", line);
    rename(mapPath, bakPath);
    FILE *mf = fopen(mapPath, "w");
    if (mf)
    {
        fprintf(mf, "# written by recomp/pad_calibrate.sh for \"%s\"\n%s\n", jname ? jname : "?", line);
        fclose(mf);
    }
    printf("mapping written to %s:\n%s\n", mapPath, line);
    const int added = glfwUpdateGamepadMappings(line);
    fprintf(rep, "glfwUpdateGamepadMappings: %d, now a gamepad: %s\n", added, glfwJoystickIsGamepad(jid) ? "yes" : "no");

    // check with the new mapping: presses counted per PS2 button
    static const struct { int ray; const char *ps2; } kMap[] = {
        {GAMEPAD_BUTTON_RIGHT_FACE_DOWN, "CROSS"}, {GAMEPAD_BUTTON_RIGHT_FACE_RIGHT, "CIRCLE"},
        {GAMEPAD_BUTTON_RIGHT_FACE_LEFT, "SQUARE"}, {GAMEPAD_BUTTON_RIGHT_FACE_UP, "TRIANGLE"},
        {GAMEPAD_BUTTON_LEFT_TRIGGER_1, "L1"}, {GAMEPAD_BUTTON_RIGHT_TRIGGER_1, "R1"},
        {GAMEPAD_BUTTON_LEFT_TRIGGER_2, "L2"}, {GAMEPAD_BUTTON_RIGHT_TRIGGER_2, "R2"},
        {GAMEPAD_BUTTON_MIDDLE_RIGHT, "START"}, {GAMEPAD_BUTTON_MIDDLE_LEFT, "SELECT"},
        {GAMEPAD_BUTTON_LEFT_FACE_UP, "UP"}, {GAMEPAD_BUTTON_LEFT_FACE_DOWN, "DOWN"},
        {GAMEPAD_BUTTON_LEFT_FACE_LEFT, "LEFT"}, {GAMEPAD_BUTTON_LEFT_FACE_RIGHT, "RIGHT"},
        {GAMEPAD_BUTTON_LEFT_THUMB, "L3"}, {GAMEPAD_BUTTON_RIGHT_THUMB, "R3"}};
    const int nMap = (int)(sizeof(kMap) / sizeof(kMap[0]));
    int presses[32] = {0};
    int prevDown[32] = {0};
    const double tCheck = GetTime() + 20.0;
    while (!WindowShouldClose() && GetTime() < tCheck)
    {
        BeginDrawing();
        ClearBackground(RAYWHITE);
        DrawText(TextFormat("Check (%.0f s): press each button ONCE, move the sticks. Esc = done.", tCheck - GetTime()), 20, 14,
                 18, BLACK);
        for (int i = 0; i < nMap; ++i)
        {
            const int down = IsGamepadButtonDown(jid, kMap[i].ray);
            if (down && !prevDown[i]) ++presses[i];
            prevDown[i] = down;
            DrawText(TextFormat("%s %d", kMap[i].ps2, presses[i]), 20 + (i % 4) * 180, 50 + (i / 4) * 30, 20,
                     down ? RED : (presses[i] > 1 ? ORANGE : DARKGRAY));
        }
        DrawText(TextFormat("left  X %+.2f  Y %+.2f   right X %+.2f  Y %+.2f   L2 %+.2f  R2 %+.2f",
                            GetGamepadAxisMovement(jid, GAMEPAD_AXIS_LEFT_X), GetGamepadAxisMovement(jid, GAMEPAD_AXIS_LEFT_Y),
                            GetGamepadAxisMovement(jid, GAMEPAD_AXIS_RIGHT_X), GetGamepadAxisMovement(jid, GAMEPAD_AXIS_RIGHT_Y),
                            GetGamepadAxisMovement(jid, GAMEPAD_AXIS_LEFT_TRIGGER),
                            GetGamepadAxisMovement(jid, GAMEPAD_AXIS_RIGHT_TRIGGER)),
                 20, 190, 18, DARKBLUE);
        EndDrawing();
    }
    fprintf(rep, "check (presses counted per PS2 button with the new mapping):");
    for (int i = 0; i < nMap; ++i) fprintf(rep, " %s=%d", kMap[i].ps2, presses[i]);
    fprintf(rep, "\n");
    fclose(rep);
    CloseWindow();
    printf("report: %s\n", reportPath);
    return 0;
}
