/*
 * The PMIC of an Exynos 7904 (the Galaxy A40's S2MPU08) through ACPM, Samsung's power-management firmware:
 * see bsd/dev/exynos_acpm.c.
 */
#ifndef _SYS_EXYNOS_ACPM_H_
#define _SYS_EXYNOS_ACPM_H_

#include <stdint.h>

#define ACPM_PMIC_TOP           0x00    /* S2MPU08's blocks on its bus (I2C_ADDR_TOP, I2C_ADDR_PMIC) */
#define ACPM_PMIC_PMIC          0x01

/* 0 on success; else an errno (EIO: the firmware answered with an error, ETIMEDOUT: it did not answer). */
int exynos_acpm_pmic_read(uint8_t block, uint8_t reg, uint8_t *val);
int exynos_acpm_pmic_write(uint8_t block, uint8_t reg, uint8_t val);

#endif /* _SYS_EXYNOS_ACPM_H_ */
