//! Ivy — compositor Wayland estilo macOS (Spaces fullscreen).
//!
//! Uso:
//!   ivy                    # TTY direto via KMS/DRM (uso real no MacBook)
//!   ivy --tty-udev         # idem, explícito
//!   ivy --winit            # aninhado (dev, dentro de outra sessão gráfica)
//!   ivy --config PATH      # config.toml alternativo

use ivy::config::Config;

fn print_usage() {
    println!("Ivy — compositor Wayland (Smithay) com Spaces estilo macOS");
    println!();
    println!("USO: ivy [--tty-udev|--winit] [--config PATH]");
    println!("     ivy ctl <comando>");
    println!();
    println!("  --tty-udev      direto no TTY (KMS/DRM + libseat) [padrão]");
    println!("  --winit         aninhado em outra sessão gráfica (dev)");
    println!("  --config PATH   arquivo de configuração (padrão: ~/.config/ivy/config.toml)");
    println!("  ctl <comando>   envia comando ao Ivy ativo (ex.: edit copy, quit)");
    println!("  -h, --help      esta ajuda");
    println!();
    println!("Atalhos: Cmd+←/→ troca de Space · swipe 3 dedos troca de Space");
    println!("         Cmd+Tab troca de app · Cmd+Space launcher · Cmd+Q fecha");
    println!("         Sair: menu ♠ da barra · Ctrl+Alt+Backspace");
}

fn run_ctl(args: &[String]) {
    use std::io::{BufRead, Read, Write};
    let cmd = args.join(" ");
    let cmd = cmd.trim();
    if cmd.is_empty() {
        eprintln!("Uso: ivy ctl <comando>");
        std::process::exit(2);
    }
    if cmd == "watch-close-button" {
        println!("{{\"text\":\"\"}}");
        let _ = std::io::stdout().flush();
        let path = ivy::state::ctl_socket_path();
        let Ok(mut stream) = std::os::unix::net::UnixStream::connect(&path) else {
            return;
        };
        if writeln!(stream, "watch-close-button")
            .and_then(|_| stream.flush())
            .is_err()
        {
            return;
        }
        let _ = stream.shutdown(std::net::Shutdown::Write);
        let reader = std::io::BufReader::new(stream);
        let mut stdout = std::io::stdout();
        for line in reader.lines() {
            let Ok(line) = line else { break };
            if writeln!(stdout, "{line}").and_then(|_| stdout.flush()).is_err() {
                break;
            }
        }
        return;
    }
    if cmd == "close-button" {
        let path = ivy::state::ctl_socket_path();
        let Ok(mut stream) = std::os::unix::net::UnixStream::connect(&path) else {
            println!("{{\"text\":\"\"}}");
            return;
        };
        if writeln!(stream, "close-button")
            .and_then(|_| stream.flush())
            .is_err()
        {
            println!("{{\"text\":\"\"}}");
            return;
        }
        let _ = stream.shutdown(std::net::Shutdown::Write);
        let mut out = String::new();
        let _ = stream.read_to_string(&mut out);
        if out.trim().is_empty() {
            println!("{{\"text\":\"\"}}");
        } else {
            print!("{out}");
            let _ = std::io::stdout().flush();
        }
        return;
    }
    if cmd == "watch-active-app" {
        println!("{{\"text\":\"\"}}");
        let _ = std::io::stdout().flush();
        let path = ivy::state::ctl_socket_path();
        let Ok(mut stream) = std::os::unix::net::UnixStream::connect(&path) else {
            return;
        };
        if writeln!(stream, "watch-active-app")
            .and_then(|_| stream.flush())
            .is_err()
        {
            return;
        }
        let _ = stream.shutdown(std::net::Shutdown::Write);
        let reader = std::io::BufReader::new(stream);
        let mut stdout = std::io::stdout();
        for line in reader.lines() {
            let Ok(line) = line else { break };
            if writeln!(stdout, "{line}").and_then(|_| stdout.flush()).is_err() {
                break;
            }
        }
        return;
    }
    if cmd == "active-app" {
        let path = ivy::state::ctl_socket_path();
        let Ok(mut stream) = std::os::unix::net::UnixStream::connect(&path) else {
            println!("NONE\tIvy\t0\t");
            return;
        };
        if writeln!(stream, "active-app")
            .and_then(|_| stream.flush())
            .is_err()
        {
            println!("NONE\tIvy\t0\t");
            return;
        }
        let _ = stream.shutdown(std::net::Shutdown::Write);
        let mut out = String::new();
        let _ = stream.read_to_string(&mut out);
        if out.trim().is_empty() {
            println!("NONE\tIvy\t0\t");
        } else {
            print!("{out}");
            let _ = std::io::stdout().flush();
        }
        return;
    }
    if cmd.starts_with("edit ") || cmd.starts_with("file ") || cmd.starts_with("view ") {
        // Aguarda o menu liberar o popup grab antes de injetar teclas.
        std::thread::sleep(std::time::Duration::from_millis(60));
    }
    let path = ivy::state::ctl_socket_path();
    match std::os::unix::net::UnixStream::connect(&path) {
        Ok(mut stream) => {
            if let Err(err) = writeln!(stream, "{cmd}").and_then(|_| stream.flush()) {
                eprintln!("ivy ctl: falha ao enviar comando: {err}");
                std::process::exit(1);
            }
            let _ = stream.shutdown(std::net::Shutdown::Write);
        }
        Err(err) => {
            eprintln!("ivy ctl: não foi possível conectar em {}: {err}", path.display());
            std::process::exit(1);
        }
    }
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.first().map(String::as_str) == Some("ctl") {
        run_ctl(&args[1..]);
        return;
    }

    // Menu da barra/scripts controlam o Ivy via sinais (ver state.rs).
    ivy::state::install_signal_handlers();

    if let Ok(env_filter) = tracing_subscriber::EnvFilter::try_from_default_env() {
        tracing_subscriber::fmt().compact().with_env_filter(env_filter).init();
    } else {
        tracing_subscriber::fmt().compact().init();
    }

    let mut backend = "tty-udev";
    let mut config_path: Option<String> = None;

    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--tty-udev" | "--tty" => backend = "tty-udev",
            "--winit" => backend = "winit",
            "--config" => {
                i += 1;
                config_path = args.get(i).cloned();
                if config_path.is_none() {
                    eprintln!("--config precisa de um caminho");
                    std::process::exit(2);
                }
            }
            "-h" | "--help" => {
                print_usage();
                return;
            }
            other => {
                eprintln!("argumento desconhecido: {other}");
                print_usage();
                std::process::exit(2);
            }
        }
        i += 1;
    }

    let config = Config::load(config_path.as_deref());

    match backend {
        "winit" => {
            tracing::info!("iniciando Ivy com backend winit (aninhado)");
            ivy::winit::run_winit(config);
        }
        _ => {
            tracing::info!("iniciando Ivy no TTY (udev/KMS)");
            ivy::udev::run_udev(config);
        }
    }
}
