#include "main.h"
#include <stdio.h>
#include <string.h>

/* =========================================================
 * PIN LCD (da main.h CubeMX):
 *   RS=PB7  RW=PB6  EN=PA10
 *   DB4=PB10  DB5=PB4  DB6=PB5  DB7=PA15
 *
 * I2C: SCL=PB8  SDA=PB9
 * LIS2DW12 SA0=GND → indirizzo 0x18
 * ========================================================= */

I2C_HandleTypeDef hi2c1;
UART_HandleTypeDef huart2;

/* =========================================================
 * LCD
 * ========================================================= */
static void lcd_pulse(void)
{
    HAL_GPIO_WritePin(en_GPIO_Port, en_Pin, GPIO_PIN_SET);
    HAL_Delay(1);
    HAL_GPIO_WritePin(en_GPIO_Port, en_Pin, GPIO_PIN_RESET);
    HAL_Delay(1);
}

static void lcd_nibble(uint8_t n, uint8_t rs)
{
    HAL_GPIO_WritePin(rs_GPIO_Port, rs_Pin, rs ? GPIO_PIN_SET : GPIO_PIN_RESET);
    HAL_GPIO_WritePin(rw_GPIO_Port, rw_Pin, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(db4_GPIO_Port, db4_Pin, (n & 0x01) ? GPIO_PIN_SET : GPIO_PIN_RESET);
    HAL_GPIO_WritePin(db5_GPIO_Port, db5_Pin, (n & 0x02) ? GPIO_PIN_SET : GPIO_PIN_RESET);
    HAL_GPIO_WritePin(db6_GPIO_Port, db6_Pin, (n & 0x04) ? GPIO_PIN_SET : GPIO_PIN_RESET);
    HAL_GPIO_WritePin(db7_GPIO_Port, db7_Pin, (n & 0x08) ? GPIO_PIN_SET : GPIO_PIN_RESET);
    lcd_pulse();
}

static void lcd_byte(uint8_t b, uint8_t rs)
{
    lcd_nibble(b >> 4, rs);
    lcd_nibble(b & 0x0F, rs);
    HAL_Delay(1);
}

static void lcd_cmd(uint8_t c)       { lcd_byte(c, 0); }
static void lcd_char(uint8_t c)      { lcd_byte(c, 1); }
static void lcd_pos(uint8_t r, uint8_t c) { lcd_cmd(r == 0 ? 0x80+c : 0xC0+c); }
static void lcd_str(const char *s)   { while(*s) lcd_char((uint8_t)*s++); }
static void lcd_clr(void)            { lcd_cmd(0x01); HAL_Delay(2); }

static void lcd_init(void)
{
    HAL_Delay(50);
    lcd_nibble(0x03, 0); HAL_Delay(5);
    lcd_nibble(0x03, 0); HAL_Delay(2);
    lcd_nibble(0x03, 0); HAL_Delay(1);
    lcd_nibble(0x02, 0); HAL_Delay(1);
    lcd_cmd(0x28);
    lcd_cmd(0x0C);
    lcd_cmd(0x06);
    lcd_cmd(0x01); HAL_Delay(2);
}

/* =========================================================
 * I2C helpers
 * ========================================================= */
#define ADDR  (0x18 << 1)

static void reg_write(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = {reg, val};
    HAL_I2C_Master_Transmit(&hi2c1, ADDR, buf, 2, 100);
}

static uint8_t reg_read(uint8_t reg)
{
    uint8_t val = 0;
    HAL_I2C_Master_Transmit(&hi2c1, ADDR, &reg, 1, 100);
    HAL_I2C_Master_Receive (&hi2c1, ADDR | 0x01, &val, 1, 100);
    return val;
}

static void regs_read(uint8_t reg, uint8_t *buf, uint8_t len)
{
    HAL_I2C_Master_Transmit(&hi2c1, ADDR, &reg, 1, 100);
    HAL_I2C_Master_Receive (&hi2c1, ADDR | 0x01, buf, len, 100);
}

/* =========================================================
 * LIS2DW12
 * ========================================================= */
static uint8_t sensor_ok = 0;

static void sensor_init(void)
{
    uint8_t id = reg_read(0x0F); /* WHO_AM_I */
    if (id != 0x44) {
        sensor_ok = 0;
        return;
    }

    /* CTRL2: BDU=1 (bit3) — blocca registri durante lettura */
    reg_write(0x21, 0x08);
    HAL_Delay(1);

    /* CTRL1: ODR=100Hz (0100), MODE=High-Performance (10), LP_MODE=00
     * bits: ODR[3:0]=0100, MODE[1:0]=10, LP_MODE[1:0]=00 → 0x44 */
    reg_write(0x20, 0x44);
    HAL_Delay(20); /* attendi primo campione */

    sensor_ok = 1;
}

static void sensor_read(float *ax, float *ay, float *az)
{
    /* Aspetta DRDY (bit0 di STATUS 0x27), max 50ms */
    uint32_t t = HAL_GetTick();
    while (!(reg_read(0x27) & 0x01)) {
        if (HAL_GetTick() - t > 50) break;
    }

    uint8_t raw[6];
    regs_read(0x28, raw, 6);

    int16_t x = (int16_t)((raw[1] << 8) | raw[0]);
    int16_t y = (int16_t)((raw[3] << 8) | raw[2]);
    int16_t z = (int16_t)((raw[5] << 8) | raw[4]);

    /* High-Performance 14bit left-aligned → >>2, sens=0.244mg/LSB, ×9.81 → m/s² */
    *ax = (float)(x >> 2) * 0.000244f * 9.81f;
    *ay = (float)(y >> 2) * 0.000244f * 9.81f;
    *az = (float)(z >> 2) * 0.000244f * 9.81f;
}

/* =========================================================
 * Utility: float → stringa " 9.81" o "-1.23"
 * ========================================================= */
static void fstr(float v, char *buf)
{
    int neg = (v < 0.0f);
    if (neg) v = -v;
    int a = (int)v;
    int b = (int)((v - a) * 100.0f + 0.5f);
    if (b >= 100) { a++; b -= 100; }
    snprintf(buf, 8, "%s%d.%02d", neg ? "-" : " ", a, b);
}

/* =========================================================
 * CLOCK + PERIFERICHE
 * ========================================================= */
void SystemClock_Config(void)
{
    RCC_OscInitTypeDef o = {0};
    RCC_ClkInitTypeDef c = {0};
    __HAL_FLASH_SET_LATENCY(FLASH_LATENCY_1);
    o.OscillatorType = RCC_OSCILLATORTYPE_HSE;
    o.HSEState       = RCC_HSE_ON;
    if (HAL_RCC_OscConfig(&o) != HAL_OK) Error_Handler();
    c.ClockType      = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK|RCC_CLOCKTYPE_PCLK1;
    c.SYSCLKSource   = RCC_SYSCLKSOURCE_HSE;
    c.SYSCLKDivider  = RCC_SYSCLK_DIV1;
    c.AHBCLKDivider  = RCC_HCLK_DIV1;
    c.APB1CLKDivider = RCC_APB1_DIV1;
    if (HAL_RCC_ClockConfig(&c, FLASH_LATENCY_1) != HAL_OK) Error_Handler();
}

static void MX_I2C1_Init(void)
{
    hi2c1.Instance             = I2C1;
    hi2c1.Init.Timing          = 0x10805D88;
    hi2c1.Init.OwnAddress1     = 0;
    hi2c1.Init.AddressingMode  = I2C_ADDRESSINGMODE_7BIT;
    hi2c1.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
    hi2c1.Init.OwnAddress2     = 0;
    hi2c1.Init.OwnAddress2Masks= I2C_OA2_NOMASK;
    hi2c1.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
    hi2c1.Init.NoStretchMode   = I2C_NOSTRETCH_DISABLE;
    if (HAL_I2C_Init(&hi2c1) != HAL_OK) Error_Handler();
    if (HAL_I2CEx_ConfigAnalogFilter(&hi2c1, I2C_ANALOGFILTER_ENABLE) != HAL_OK) Error_Handler();
    if (HAL_I2CEx_ConfigDigitalFilter(&hi2c1, 0) != HAL_OK) Error_Handler();
}

static void MX_USART2_UART_Init(void)
{
    huart2.Instance            = USART2;
    huart2.Init.BaudRate       = 115200;
    huart2.Init.WordLength     = UART_WORDLENGTH_8B;
    huart2.Init.StopBits       = UART_STOPBITS_1;
    huart2.Init.Parity         = UART_PARITY_NONE;
    huart2.Init.Mode           = UART_MODE_TX_RX;
    huart2.Init.HwFlowCtl      = UART_HWCONTROL_NONE;
    huart2.Init.OverSampling   = UART_OVERSAMPLING_16;
    huart2.Init.OneBitSampling = UART_ONE_BIT_SAMPLE_DISABLE;
    huart2.Init.ClockPrescaler = UART_PRESCALER_DIV1;
    huart2.AdvancedInit.AdvFeatureInit = UART_ADVFEATURE_NO_INIT;
    if (HAL_UART_Init(&huart2) != HAL_OK) Error_Handler();
}

static void MX_GPIO_Init(void)
{
    GPIO_InitTypeDef g = {0};
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOF_CLK_ENABLE();
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();

    HAL_GPIO_WritePin(GPIOB, db4_Pin|db5_Pin|db6_Pin|rw_Pin|rs_Pin, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(GPIOA, en_Pin|db7_Pin, GPIO_PIN_RESET);

    g.Pin   = db4_Pin|db5_Pin|db6_Pin|rw_Pin|rs_Pin;
    g.Mode  = GPIO_MODE_OUTPUT_PP;
    g.Pull  = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPIOB, &g);

    g.Pin = en_Pin|db7_Pin;
    HAL_GPIO_Init(GPIOA, &g);
}

/* =========================================================
 * MAIN
 * ========================================================= */
int main(void)
{
    HAL_Init();
    SystemClock_Config();
    MX_GPIO_Init();
    MX_USART2_UART_Init();
    MX_I2C1_Init();

    lcd_init();
    lcd_pos(0,0); lcd_str("  LIS2DW12      ");
    lcd_pos(1,0); lcd_str("  STM32C031C6   ");
    HAL_Delay(1500);
    lcd_clr();

    sensor_init();

    if (!sensor_ok) {
        lcd_pos(0,0); lcd_str("SENSOR ERROR    ");
        lcd_pos(1,0); lcd_str("WHO_AM_I failed ");
        while(1);
    }

    lcd_pos(0,0); lcd_str("  Sensor OK!    ");
    HAL_Delay(800);
    lcd_clr();

    float ax, ay, az;
    char sa[8], sb[8];
    uint32_t frame = 0;

    while (1)
    {
        sensor_read(&ax, &ay, &az);

        /*
         * Schermata A (frame pari):  X e Y
         * Schermata B (frame dispari): Z e modulo
         * Cambia ogni 2 secondi (4 letture × 500ms)
         */
        if ((frame / 4) % 2 == 0) {
            fstr(ax, sa); fstr(ay, sb);
            char l1[17], l2[17];
            snprintf(l1, 17, "X:%-6s m/s2   ", sa);
            snprintf(l2, 17, "Y:%-6s m/s2   ", sb);
            lcd_pos(0,0); lcd_str(l1);
            lcd_pos(1,0); lcd_str(l2);
        } else {
            fstr(az, sa);
            /* modulo |a| = sqrt(x²+y²+z²) */
            float mag = ax*ax + ay*ay + az*az;
            float s = mag;
            if (s > 0.0f) {
                /* Newton-Raphson per sqrt */
                float h = s * 0.5f, y2 = s;
                y2 = y2 * (1.5f - h * y2 * y2);
                y2 = y2 * (1.5f - h * y2 * y2);
                s = 1.0f / y2;
            }
            fstr(s, sb);
            char l1[17], l2[17];
            snprintf(l1, 17, "Z:%-6s m/s2   ", sa);
            snprintf(l2, 17, "|A|:%-5s m/s2 ", sb);
            lcd_pos(0,0); lcd_str(l1);
            lcd_pos(1,0); lcd_str(l2);
        }

        frame++;
        HAL_Delay(500);
    }
}

void Error_Handler(void)
{
    __disable_irq();
    while(1) {}
}

#ifdef USE_FULL_ASSERT
void assert_failed(uint8_t *file, uint32_t line) {}
#endif
