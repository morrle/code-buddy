use clap::Parser;
use colored::*;

use code_buddy::cli::{Cli, Commands};
use code_buddy::commands;
use code_buddy::error::Result;

#[tokio::main]
async fn main() {
    if let Err(err) = run().await {
        eprintln!("{} {}", "错误:".red().bold(), err);
        std::process::exit(1);
    }
}

async fn run() -> Result<()> {
    let cli = Cli::parse();

    match cli.command {
        Commands::Scan(args) => commands::connect::run_scan(args, &cli.global).await,
        Commands::Connect(args) => commands::connect::run_connect(args, &cli.global).await,
        Commands::Disconnect => commands::connect::run_disconnect(&cli.global).await,
        Commands::Status(args) => commands::connect::run_status(args, &cli.global).await,
        Commands::Reboot(args) => commands::power::run_reboot(args, &cli.global).await,
        Commands::Shutdown(args) => commands::power::run_shutdown(args, &cli.global).await,
        Commands::Wifi(args) => commands::wifi::run_wifi(args, &cli.global).await,
        Commands::Location(args) => commands::location::run_location(args, &cli.global).await,
        Commands::Weather(args) => commands::weather::run_weather(args, &cli.global).await,
        Commands::Refresh(args) => commands::refresh::run_refresh(args, &cli.global).await,
        Commands::Info(args) => commands::info::run_info(args, &cli.global).await,
        Commands::Backup(args) => commands::backup::run_backup(args, &cli.global).await,
        Commands::Desktop(args) => commands::desktop::run_desktop(args, &cli.global).await,
        Commands::Logs(args) => commands::logs::run_logs(args, &cli.global).await,
        Commands::Stream(args) => commands::stream::run_stream(args, &cli.global).await,
        Commands::Agent(args) => commands::agent::run_agent(args, &cli.global).await,
        Commands::Version => {
            commands::version::run_version(&cli.global);
            Ok(())
        }
        Commands::BleDaemon(args) => {
            code_buddy::transport::ble_daemon::run_ble_daemon(
                args.target,
                args.idle_secs,
                args.connect_timeout,
                args.state_file,
                args.startup_file,
            )
            .await
        }
    }
}
