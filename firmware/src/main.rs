#![no_std]
#![no_main]

use core::cell::RefCell;

use embedded_graphics::{
    mono_font::{ascii::FONT_5X8, MonoTextStyle},
    pixelcolor::BinaryColor,
    prelude::*,
    primitives::{Line, PrimitiveStyle},
    text::{Alignment, Text},
};
use esp_backtrace as _;
use esp_hal::clock::CpuClock;
use esp_hal::gpio::{AnyPin, DriveMode, Flex, InputConfig, OutputConfig, Pull};
use esp_hal::i2c::master::{BusTimeout, Config as I2cConfig, I2c, SoftwareTimeout};
use esp_hal::peripherals::I2C0;
use esp_hal::time::{Duration, Instant, Rate};
use ssd1306::{prelude::*, I2CDisplayInterface, Ssd1306};

esp_bootloader_esp_idf::esp_app_desc!();

// OLED：硬件 I2C0，实测 SDA=GPIO5 / SCL=GPIO4
const OLED_SDA: u8 = 5;
const OLED_SCL: u8 = 4;
const OLED_ADDR: u8 = 0x3C;

// IMU：C2 只有一个硬件 I2C，这路用软件 I2C；SDA=GPIO18 / SCL=GPIO10
const IMU_SDA: u8 = 18;
const IMU_SCL: u8 = 10;
const IMU_ADDR: u8 = 0x69; // MPU6500 AD0 接 3V3
const ACCEL_LSB_PER_G: f32 = 8192.0; // ±4g

const WIDTH: i32 = 128;
const HEIGHT: i32 = 64;

fn flex_pin(pin: u8) -> Flex<'static> {
    let mut flex = Flex::new(unsafe { AnyPin::steal(pin) });
    flex.apply_input_config(&InputConfig::default().with_pull(Pull::Up));
    flex.apply_output_config(
        &OutputConfig::default()
            .with_drive_mode(DriveMode::OpenDrain)
            .with_pull(Pull::Up),
    );
    flex.set_input_enable(true);
    flex.set_output_enable(true);
    flex.set_high();
    flex
}

fn wait_us(us: u64) {
    let start = Instant::now();
    while start.elapsed() < Duration::from_micros(us) {
        core::hint::spin_loop();
    }
}

fn wait_ms(ms: u32) {
    wait_us(ms as u64 * 1000);
}

/// 屏可能在上次传输被打断后把 SDA 拉低，先打 9 个时钟再发 STOP 解锁总线
fn bus_recover() {
    let mut sda = flex_pin(OLED_SDA);
    let mut scl = flex_pin(OLED_SCL);

    for _ in 0..9 {
        scl.set_low();
        wait_us(5);
        scl.set_high();
        wait_us(5);
    }

    sda.set_low();
    wait_us(5);
    scl.set_low();
    wait_us(5);
    scl.set_high();
    wait_us(5);
    sda.set_high();
    wait_us(5);
}

fn make_i2c(freq_khz: u32) -> I2c<'static, esp_hal::Blocking> {
    I2c::new(
        unsafe { I2C0::steal() },
        I2cConfig::default()
            .with_frequency(Rate::from_khz(freq_khz))
            .with_timeout(BusTimeout::BusCycles(20_000))
            .with_software_timeout(SoftwareTimeout::PerByte(Duration::from_millis(1))),
    )
    .unwrap()
    .with_sda(flex_pin(OLED_SDA))
    .with_scl(flex_pin(OLED_SCL))
}

/// ssd1306 需要独占接口，这里用 RefCell 让总线可被别的代码借用
struct Bus<'a>(&'a RefCell<I2c<'static, esp_hal::Blocking>>);

impl embedded_hal::i2c::ErrorType for Bus<'_> {
    type Error = esp_hal::i2c::master::Error;
}

impl embedded_hal::i2c::I2c for Bus<'_> {
    fn transaction(
        &mut self,
        address: u8,
        operations: &mut [embedded_hal::i2c::Operation<'_>],
    ) -> Result<(), Self::Error> {
        let mut bus = self.0.borrow_mut();
        for op in operations {
            match op {
                embedded_hal::i2c::Operation::Write(buf) => bus.write(address, buf)?,
                embedded_hal::i2c::Operation::Read(buf) => bus.read(address, buf)?,
            }
        }
        Ok(())
    }
}

/// 位操作 I2C，100 kHz 左右
struct SoftI2c {
    sda: Flex<'static>,
    scl: Flex<'static>,
}

impl SoftI2c {
    fn new(sda: u8, scl: u8) -> Self {
        Self {
            sda: flex_pin(sda),
            scl: flex_pin(scl),
        }
    }

    fn half(&self) {
        wait_us(5);
    }

    fn start(&mut self) {
        self.sda.set_high();
        self.scl.set_high();
        self.half();
        self.sda.set_low();
        self.half();
        self.scl.set_low();
        self.half();
    }

    fn stop(&mut self) {
        self.sda.set_low();
        self.half();
        self.scl.set_high();
        self.half();
        self.sda.set_high();
        self.half();
    }

    fn write_byte(&mut self, byte: u8) -> bool {
        for i in (0..8).rev() {
            self.sda.set_level(if (byte >> i) & 1 == 1 {
                esp_hal::gpio::Level::High
            } else {
                esp_hal::gpio::Level::Low
            });
            self.half();
            self.scl.set_high();
            self.half();
            self.scl.set_low();
            self.half();
        }
        self.sda.set_high();
        self.half();
        self.scl.set_high();
        self.half();
        let ack = !self.sda.is_high();
        self.scl.set_low();
        self.half();
        ack
    }

    fn read_byte(&mut self, ack: bool) -> u8 {
        let mut byte = 0u8;
        self.sda.set_high();
        for _ in 0..8 {
            self.half();
            self.scl.set_high();
            self.half();
            byte = (byte << 1) | if self.sda.is_high() { 1 } else { 0 };
            self.scl.set_low();
        }
        // ACK / NACK
        self.sda.set_level(if ack {
            esp_hal::gpio::Level::Low
        } else {
            esp_hal::gpio::Level::High
        });
        self.half();
        self.scl.set_high();
        self.half();
        self.scl.set_low();
        self.sda.set_high();
        self.half();
        byte
    }

    fn write_reg(&mut self, addr: u8, reg: u8, val: u8) -> bool {
        self.start();
        let ok = self.write_byte(addr << 1) && self.write_byte(reg) && self.write_byte(val);
        self.stop();
        ok
    }

    fn read_regs(&mut self, addr: u8, reg: u8, buf: &mut [u8]) -> bool {
        self.start();
        if !(self.write_byte(addr << 1) && self.write_byte(reg)) {
            self.stop();
            return false;
        }
        self.start();
        if !self.write_byte((addr << 1) | 1) {
            self.stop();
            return false;
        }
        for i in 0..buf.len() {
            buf[i] = self.read_byte(i + 1 < buf.len());
        }
        self.stop();
        true
    }
}

fn mpu_who_am_i(bus: &mut SoftI2c, addr: u8) -> Option<u8> {
    let mut id = [0u8; 1];
    bus.read_regs(addr, 0x75, &mut id).then_some(id[0])
}

fn mpu_init(bus: &mut SoftI2c, addr: u8) {
    bus.write_reg(addr, 0x6B, 0x80); // 复位
    wait_ms(100);
    bus.write_reg(addr, 0x6B, 0x01); // 唤醒，PLL 时钟
    bus.write_reg(addr, 0x1A, 0x03); // DLPF ~44 Hz
    bus.write_reg(addr, 0x1C, 0x08); // 加速度 ±4g
}

fn mpu_accel(bus: &mut SoftI2c, addr: u8) -> Option<[f32; 3]> {
    let mut b = [0u8; 6];
    if !bus.read_regs(addr, 0x3B, &mut b) {
        return None;
    }
    Some([
        i16::from_be_bytes([b[0], b[1]]) as f32 / ACCEL_LSB_PER_G,
        i16::from_be_bytes([b[2], b[3]]) as f32 / ACCEL_LSB_PER_G,
        i16::from_be_bytes([b[4], b[5]]) as f32 / ACCEL_LSB_PER_G,
    ])
}

const VERTICES: [[f32; 3]; 8] = [
    [-1.0, -1.0, -1.0],
    [1.0, -1.0, -1.0],
    [1.0, 1.0, -1.0],
    [-1.0, 1.0, -1.0],
    [-1.0, -1.0, 1.0],
    [1.0, -1.0, 1.0],
    [1.0, 1.0, 1.0],
    [-1.0, 1.0, 1.0],
];
const EDGES: [[usize; 2]; 12] = [
    [0, 1],
    [1, 2],
    [2, 3],
    [3, 0],
    [4, 5],
    [5, 6],
    [6, 7],
    [7, 4],
    [0, 4],
    [1, 5],
    [2, 6],
    [3, 7],
];

#[esp_hal::main]
fn main() -> ! {
    let config = esp_hal::Config::default().with_cpu_clock(CpuClock::_120MHz);
    let _peripherals = esp_hal::init(config);

    esp_println::println!("boot");
    bus_recover();

    // 先试 400 kHz，失败退 100 kHz
    let (mut i2c, speed) = {
        let mut fast = make_i2c(400);
        if fast.write(OLED_ADDR, &[0x00]).is_ok() {
            (fast, 400)
        } else {
            esp_println::println!("400 kHz failed, fallback 100 kHz");
            (make_i2c(100), 100)
        }
    };
    let Some(display_addr) = [OLED_ADDR, 0x3D]
        .into_iter()
        .find(|addr| i2c.write(*addr, &[0x00]).is_ok())
    else {
        esp_println::println!("no oled found");
        loop {}
    };
    esp_println::println!("oled 0x{:02X} @ {} kHz", display_addr, speed);

    let bus = RefCell::new(i2c);

    // IMU：软件 I2C
    let mut imu = SoftI2c::new(IMU_SDA, IMU_SCL);
    wait_ms(10);
    let imu_ok = match mpu_who_am_i(&mut imu, IMU_ADDR) {
        Some(id) => {
            esp_println::println!("mpu6500 at 0x{:02X}, who_am_i 0x{:02X}", IMU_ADDR, id);
            mpu_init(&mut imu, IMU_ADDR);
            true
        }
        None => {
            esp_println::println!("no imu, use time-based rotation");
            false
        }
    };

    let interface = I2CDisplayInterface::new_custom_address(Bus(&bus), display_addr);
    let mut display = Ssd1306::new(interface, DisplaySize128x64, DisplayRotation::Rotate0)
        .into_buffered_graphics_mode();
    if display.init().is_err() {
        esp_println::println!("ssd1306 init failed");
        loop {}
    }
    display.clear(BinaryColor::Off).ok();
    esp_println::println!("ssd1306 ready");

    let stroke = PrimitiveStyle::with_stroke(BinaryColor::On, 1);
    let label = MonoTextStyle::new(&FONT_5X8, BinaryColor::On);

    let mut t: f32 = 0.0;
    let mut roll: f32 = 0.0;
    let mut pitch: f32 = 0.0;
    let mut accel = [0.0f32; 3];
    let mut next_frame = Instant::now();
    let mut frames: u32 = 0;

    loop {
        if next_frame.elapsed() < Duration::from_millis(33) {
            continue;
        }
        next_frame = Instant::now();
        t += 0.05;

        if imu_ok {
            if let Some(a) = mpu_accel(&mut imu, IMU_ADDR) {
                accel = a;
                // 低通滤波，加速度计倾角
                let nr = libm::atan2f(a[1], libm::sqrtf(a[0] * a[0] + a[2] * a[2]));
                let np = libm::atan2f(-a[0], libm::sqrtf(a[1] * a[1] + a[2] * a[2]));
                roll = roll * 0.85 + nr * 0.15;
                pitch = pitch * 0.85 + np * 0.15;
            }
        }

        // 立方体跟随板子倾斜：绕 X 轴 = pitch，绕 Y 轴 = roll
        let (ax, ay, az) = if imu_ok {
            (-roll, -pitch, 0.0)
        } else {
            (t * 1.1, t * 1.7, t * 0.4)
        };

        display.clear(BinaryColor::Off).ok();

        let (sx, cx) = (libm::sinf(ax), libm::cosf(ax));
        let (sy, cy) = (libm::sinf(ay), libm::cosf(ay));
        let (sz, cz) = (libm::sinf(az), libm::cosf(az));

        let mut pts: [(i32, i32); 8] = [(0, 0); 8];
        for (i, v) in VERTICES.iter().enumerate() {
            let y1 = v[1] * cx - v[2] * sx;
            let z1 = v[1] * sx + v[2] * cx;
            let x2 = v[0] * cy + z1 * sy;
            let z2 = -v[0] * sy + z1 * cy;
            let x3 = x2 * cz - y1 * sz;
            let y3 = x2 * sz + y1 * cz;

            let k = 10.0 * 4.0 / (4.0 - z2);
            pts[i] = (
                WIDTH / 2 + (x3 * k) as i32,
                HEIGHT / 2 - (y3 * k) as i32,
            );
        }

        for [a, b] in EDGES {
            Line::new(
                Point::new(pts[a].0, pts[a].1),
                Point::new(pts[b].0, pts[b].1),
            )
            .into_styled(stroke)
            .draw(&mut display)
            .ok();
        }

        Text::with_alignment(
            "AI CUBE",
            Point::new(WIDTH / 2, HEIGHT - 1),
            label,
            Alignment::Center,
        )
        .draw(&mut display)
        .ok();

        display.flush().ok();

        frames += 1;
        if frames % 30 == 0 {
            esp_println::println!(
                "a=({:.2},{:.2},{:.2})g roll={:.0} pitch={:.0}",
                accel[0],
                accel[1],
                accel[2],
                roll * 57.2958,
                pitch * 57.2958
            );
        }
    }
}
