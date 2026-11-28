#![no_std]
#![no_main]

use esp_backtrace as _;
use esp_hal::clock::CpuClock;
use esp_hal::time::{Duration, Instant};
use esp_hal::gpio::{AnyPin, DriveMode, Flex, InputConfig, OutputConfig, Pull};

esp_bootloader_esp_idf::esp_app_desc!();

const SDA: u8 = 18;
const SCL: u8 = 10;

fn pin(pin: u8) -> Flex<'static> {
    let mut f = Flex::new(unsafe { AnyPin::steal(pin) });
    f.apply_input_config(&InputConfig::default().with_pull(Pull::Up));
    f.apply_output_config(&OutputConfig::default().with_drive_mode(DriveMode::OpenDrain).with_pull(Pull::Up));
    f.set_input_enable(true);
    f.set_output_enable(true);
    f.set_high();
    f
}

fn d() {
    let t = Instant::now();
    while t.elapsed() < Duration::from_micros(20) {
        core::hint::spin_loop();
    }
}

fn start(sda: &mut Flex<'static>, scl: &mut Flex<'static>) {
    sda.set_high();
    scl.set_high();
    d();
    sda.set_low();
    d();
    scl.set_low();
    d();
}

fn stop(sda: &mut Flex<'static>, scl: &mut Flex<'static>) {
    sda.set_low();
    d();
    scl.set_high();
    d();
    sda.set_high();
    d();
}

/// 返回 true 表示收到 ACK
fn write_byte(sda: &mut Flex<'static>, scl: &mut Flex<'static>, byte: u8) -> bool {
    for i in (0..8).rev() {
        if (byte >> i) & 1 == 1 {
            sda.set_high();
        } else {
            sda.set_low();
        }
        d();
        scl.set_high();
        d();
        scl.set_low();
        d();
    }
    // 第 9 个时钟读 ACK
    sda.set_high();
    d();
    scl.set_high();
    d();
    let ack = !sda.is_high();
    scl.set_low();
    d();
    ack
}

#[esp_hal::main]
fn main() -> ! {
    let _ = esp_hal::init(esp_hal::Config::default().with_cpu_clock(CpuClock::_120MHz));
    esp_println::println!("bitbang i2c scan sda=GPIO{} scl=GPIO{}", SDA, SCL);

    let mut sda = pin(SDA);
    let mut scl = pin(SCL);
    esp_println::println!(
        "idle sda={} scl={}",
        if sda.is_high() { "H" } else { "L" },
        if scl.is_high() { "H" } else { "L" }
    );

    for addr in 0x08..=0x77u8 {
        start(&mut sda, &mut scl);
        let ok = write_byte(&mut sda, &mut scl, addr << 1);
        stop(&mut sda, &mut scl);
        if ok {
            esp_println::println!("ACK 0x{:02X}", addr);
        }
    }

    esp_println::println!("scan done");
    loop {}
}
