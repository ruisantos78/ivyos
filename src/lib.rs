//! Ivy — compositor Wayland (Smithay) com Spaces fullscreen estilo macOS.
//!
//! Backends:
//! - `--tty-udev` (padrão): direto no TTY via KMS/DRM + libinput + libseat.
//! - `--winit`: aninhado em outra sessão gráfica (dev/teste).

#![warn(rust_2018_idioms)]
#![allow(clippy::too_many_arguments)]

pub mod config;
pub mod cursor;
pub mod drawing;
pub mod input_handler;
pub mod render;
pub mod screencopy;
pub mod shell;
pub mod state;
pub mod udev;
pub mod winit;

pub use state::{Backend, ClientState, IvyState};
