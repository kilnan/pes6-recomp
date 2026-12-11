// Web build, Node only: Emscripten does not pass the process environment to getenv(); the harness is configured
// through environment variables (PS2X_*, PES6_*), so copy them in before main() runs.
if (typeof process === 'object' && process.env) {
    Module['preRun'] = Module['preRun'] || [];
    Module['preRun'].push(function () {
        for (var k in process.env) ENV[k] = process.env[k];
    });
}
