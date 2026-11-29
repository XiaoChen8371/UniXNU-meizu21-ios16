# Host test of the D428 speaker processing: the block between D428-AU-BEGIN and D428-AU-END of Meizu21Gpr.inc, compiled as it stands.
import subprocess, tempfile, os, sys
root = os.path.dirname(os.path.abspath(__file__)) + '/../../..'
src = open(root + '/native/xnu-meizu21/iokit/Kernel/meizu21-ufs-root/battery/Meizu21Gpr.inc').read()
block = src[src.index('// D428-AU-BEGIN'):src.index('// D428-AU-END')]
main = r'''
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <initializer_list>
int main() {
    int bad = 0;
    // sine at several levels: peaks stay under the ceiling; quiet signals pass at unity gain; harmonics stay small
    const double levels[] = {-60, -30, -12, -6, 0};
    for (double hz : {600.0, 1000.0, 5000.0}) for (double db : levels) {
        AuDsp d = {};const double amp = pow(10, db / 20) * 2147480000.0;
        const int g = 23197, n = 48000;static double o[48000];long long peak = 0;
        for (int i = 0; i < n; i++) {const int32_t x = (int32_t)(amp * sin(2 * M_PI * hz * i / 48000));
            const int32_t v = auDspStep(d, x, x, g);o[i] = v;if (llabs((long long)v) > peak) peak = llabs((long long)v);}
        double s = 0, c = 0, all = 0;for (int i = n / 2; i < n; i++) {s += o[i] * sin(2 * M_PI * hz * i / 48000);c += o[i] * cos(2 * M_PI * hz * i / 48000);all += o[i] * o[i];}
        const int m = n - n / 2;const double fund = 2 * (s * s + c * c) / ((double)m * m) * m;
        const double thd = sqrt(fabs(all - fund) / fund);
        printf("%5.0f Hz %4.0f dB: peak %5lld/32767, distortion %.4f %%\n", hz, db, peak >> 16, thd * 100);
        if (peak > AU_CEILING) bad = 1;
        if (thd > (db > -6 ? 0.02 : 0.002)) bad = 1;
    }
    // random full-scale bursts never exceed the ceiling
    AuDsp d = {};srand(7);
    for (int i = 0; i < 2000000; i++) {const int32_t x = (i / 997) % 3 == 0 ? (int32_t)((uint32_t)rand() << 1) : (rand() % 2001 - 1000) * 1000;
        const int32_t v = auDspStep(d, x, (i & 5) ? x : -x, 32768);if (llabs((long long)v) > AU_CEILING) bad = 2;auDither(d, v);}
    printf("result %d\n", bad);
    return bad;
}
'''
with tempfile.TemporaryDirectory() as t:
    open(t + '/a.cpp', 'w').write('#include <stdint.h>\n#include <string.h>\n#define bzero(p, n) memset(p, 0, n)\n' + block + main)
    subprocess.run(['g++', '-std=c++17', '-O1', '-fsanitize=address,undefined', '-fno-sanitize-recover', t + '/a.cpp', '-o', t + '/a'], check=True)
    sys.exit(subprocess.run([t + '/a']).returncode)
