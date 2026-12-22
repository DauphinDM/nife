#[tauri::command]
fn echo(value: String) -> String {
    if value.starts_with("bench:") {
        println!("{value}");
    }
    value
}

fn main() {
    tauri::Builder::default()
        .invoke_handler(tauri::generate_handler![echo])
        .run(tauri::generate_context!())
        .unwrap();
}
