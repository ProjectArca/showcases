use axum::{
    extract::Path,
    http::{header, StatusCode},
    response::IntoResponse,
    routing::{get, post},
    Router,
};

async fn json_handler() -> impl IntoResponse {
    (
        StatusCode::OK,
        [(header::CONTENT_TYPE, "application/json")],
        r#"{"message":"hello","ok":true}"#,
    )
}

async fn user_handler(Path(id): Path<String>) -> impl IntoResponse {
    (
        StatusCode::OK,
        [(header::CONTENT_TYPE, "application/json")],
        format!(r#"{{"id":"{}","role":"member"}}"#, id),
    )
}

async fn echo_handler(body: String) -> impl IntoResponse {
    (
        StatusCode::OK,
        [(header::CONTENT_TYPE, "application/json")],
        body,
    )
}

#[tokio::main]
async fn main() {
    let port = std::env::var("PORT").unwrap_or_else(|_| "18084".to_string());
    let app = Router::new()
        .route("/json", get(json_handler))
        .route("/users/:id", get(user_handler))
        .route("/echo", post(echo_handler));
    let listener = tokio::net::TcpListener::bind(format!("127.0.0.1:{}", port))
        .await
        .unwrap();
    println!("READY");
    axum::serve(listener, app).await.unwrap();
}
