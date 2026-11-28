#![no_std]
#![no_main]

use esp_backtrace as _;
use esp_hal::clock::CpuClock;
use esp_hal::gpio::{AnyPin, DriveMode, Flex, InputConfig, OutputConfig, Pull};
use esp_hal::i2c::master::{BusTimeout, Config as I2cConfig, I2c, SoftwareTimeout};
use esp_hal::peripherals::I2C0;
use esp_hal::time::{Duration, Rate};

esp_bootloader_esp_idf::esp_app_desc!();

const SDA: u8 = 18;
const SCL: u8 = 10;

fn flex_pin(pin: u8) -> Flex<'static> {
    let mut flex = Flex::new(unsafe { AnyPin::steal(pin) });
    flex.apply_input_config(&InputConfig::default().with_pull(Pull::Up));
    flex.apply_output_config(&OutputConfig::default().with_drive_mode(DriveMode::OpenDrain).with_pull(Pull::Up));
    flex.set_input_enable(true);
    flex.set_output_enable(true);
    flex.set_high();
    flex
}

fn wait_us() {
    for _ in 0..200 {
        core::hint::spin_loop();
    }
}

/// 9 个时钟 + STOP，尝试解锁被从机拉低的总线
fn bus_recover() {
    let mut sda = flex_pin(SDA);
    let mut scl = flex_pin(SCL);
    for _ in 0..9 {
        scl.set_low();
        wait_us();
        scl.set_high();
        wait_us();
    }
    sda.set_low();
    wait_us();
    scl.set_low();
    wait_us();
    scl.set_high();
    wait_us();
    sda.set_high();
    wait_us();
}

#[esp_hal::main]
fn main() -> ! {
    let _ = esp_hal::init(esp_hal::Config::default().with_cpu_clock(CpuClock::_120MHz));

    // 诊断：推挽输出高 vs 内部上拉
    for pin in [SDA, SCL] {
        let mut f = Flex::new(unsafe { AnyPin::steal(pin) });
        f.apply_output_config(&OutputConfig::default());
        f.set_input_enable(true);
        f.set_output_enable(true);
        f.set_high();
        wait_us();
        let pp = f.is_high();
        drop(f);

        let mut g = Flex::new(unsafe { AnyPin::steal(pin) });
        g.apply_input_config(&InputConfig::default().with_pull(Pull::Up));
        g.set_input_enable(true);
        g.set_output_enable(false);
        wait_us();
        let pu = g.is_high();
        esp_println::println!("GPIO{} pushpull_high={} pullup={}", pin, pp, pu);
    }

    bus_recover();
    wait_us();

    let sda = flex_pin(SDA);
    let scl = flex_pin(SCL);
    esp_println::println!(
        "idle levels: sda(GPIO{})={} scl(GPIO{})={}",
        SDA,
        if sda.is_high() { "H" } else { "L" },
        SCL,
        if scl.is_high() { "H" } else { "L" },
    );
    drop(sda);
    drop(scl);

    let Ok(i2c) = I2c::new(
        unsafe { I2C0::steal() },
        I2cConfig::default()
            .with_frequency(Rate::from_khz(10))
            .with_timeout(BusTimeout::BusCycles(10_000))
            .with_software_timeout(SoftwareTimeout::PerByte(Duration::from_millis(1))),
    ) else {
        loop {}
    };
    let mut i2c = i2c.with_sda(flex_pin(SDA)).with_scl(flex_pin(SCL));

    for addr in 0x08..=0x77u8 {
        match i2c.write(addr, &[0x00]) {
            Ok(()) => esp_println::println!("ACK 0x{:02X}", addr),
            Err(e) => {
                if addr == 0x08 {
                    esp_println::println!("first probe err: {:?}", e);
                }
            }
        }
    }

    esp_println::println!("scan done");
    loop {}
}
