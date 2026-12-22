/* Test-only portability adapter for CMSIS-DSP 1.5.1 arm_bitreversal2.S.
 * The original table holds byte offsets of complex pairs; FFT arithmetic uses
 * the unmodified ARM CMSIS C sources. Not included in MCU builds.
 */
#include <stdint.h>
void arm_bitreversal_32(uint32_t *data, uint16_t length, const uint16_t *table)
{
    unsigned i;
    for (i = 0; i + 1u < length; i += 2u) {
        unsigned a = table[i] / 4u, b = table[i+1u] / 4u;
        uint32_t temp = data[a]; data[a]=data[b]; data[b]=temp;
        temp=data[a+1]; data[a+1]=data[b+1]; data[b+1]=temp;
    }
}
