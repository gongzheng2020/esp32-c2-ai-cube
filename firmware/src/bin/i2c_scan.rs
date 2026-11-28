#![no_std]
#![no_main]

use esp_backtrace as _;
use esp_hal::clock::CpuClock;
use esp_hal::gpio::{AnyPin, DriveMode, Flex, InputConfig, OutputConfig, Pull};
use esp_hal::i2c::master::{BusTimeout, Config as I2cConfig, I2c, SoftwareTimeout};
use esp_hal::peripherals::I2C0;
use esp_hal::time::{Duration, Rate};

esp_bootloader_esp_idf::esp_app_desc!();

// C2 可用 GPIO（排除 UART0 的 19/20）
const PINS: [u8; 10] = [0, 1, 2, 3, 4, 5, 8, 9, 10, 18];

fn flex_pin(pin: u8) -> Flex<'static> {
    let mut flex = Flex::new(unsafe { AnyPin::steal(pin) });
    flex.apply_input_config(&InputConfig::default().with_pull(Pull::Up));
    flex.apply_output_config(&OutputConfig::default().with_drive_mode(DriveMode::OpenDrain).with_pull(Pull::Up));
    flex.set_input_enable(true);
    flex.set_output_enable(true);
    flex.set_high();
    flex
}

#[esp_hal::main]
fn main() -> ! {
    let _ = esp_hal::init(esp_hal::Config::default().with_cpu_clock(CpuClock::_120MHz));
    esp_println::println!("i2c scan start");

    for &sda in &PINS {
        for &scl in &PINS {
            if sda == scl {
                continue;
            }

            let Ok(i2c) = I2c::new(
                unsafe { I2C0::steal() },
                I2cConfig::default()
                    .with_frequency(Rate::from_khz(100))
                    .with_timeout(BusTimeout::BusCycles(10_000))
                    .with_software_timeout(SoftwareTimeout::PerByte(Duration::from_millis(1))),
            ) else {
                continue;
            };
            let mut i2c = i2c.with_sda(flex_pin(sda)).with_scl(flex_pin(scl));

            esp_println::println!("pair {} {}", sda, scl);
            for addr in [0x68u8, 0x69, 0x0D] {
                if i2c.write(addr, &[0x00]).is_ok() {
                    esp_println::println!(
                        "FOUND 0x{:02X} sda=GPIO{} scl=GPIO{}",
                        addr,
                        sda,
                        scl
                    );
                }
            }
        }
    }

    esp_println::println!("i2c scan done");
    loop {}
}
