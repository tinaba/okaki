//! okaki web console (PR-070 scaffold; views PR-071..073).
//!
//! Leptos CSR (OD-1, OKK-DEC-20261225-01) built with Trunk and embedded
//! into `okakid` for same-origin serving (design §2.1). The console holds
//! zero business logic: it only renders `/admin/v1/*` JSON shapes.

use gloo_net::http::Request;
use leptos::prelude::*;
use web_sys::wasm_bindgen::JsCast;
use serde_json::Value;

async fn fetch_json(url: &str) -> Option<Value> {
    let resp = Request::get(url).send().await.ok()?;
    resp.json::<Value>().await.ok()
}

async fn post_json(url: &str, body: Option<&str>) -> Option<Value> {
    let req = if let Some(b) = body {
        Request::post(url).header("Content-Type", "application/json").body(b).ok()?
    } else {
        Request::post(url).build().ok()?
    };
    let resp = req.send().await.ok()?;
    resp.json::<Value>().await.ok()
}

fn get<'a>(v: &'a Value, path: &[&str]) -> Option<&'a Value> {
    let mut cur = v;
    for key in path {
        cur = cur.get(*key)?;
    }
    Some(cur)
}

fn as_str(v: &Value, path: &[&str]) -> String {
    get(v, path).and_then(Value::as_str).unwrap_or("—").to_string()
}

fn as_u64(v: &Value, path: &[&str]) -> u64 {
    get(v, path).and_then(Value::as_u64).unwrap_or(0)
}

fn as_bool(v: &Value, path: &[&str]) -> bool {
    get(v, path).and_then(Value::as_bool).unwrap_or(false)
}

fn input_value(id: &str) -> String {
    web_sys::window()
        .and_then(|w| w.document())
        .and_then(|d| d.get_element_by_id(id))
        .and_then(|e| e.dyn_into::<web_sys::HtmlInputElement>().ok())
        .map(|el| el.value())
        .unwrap_or_default()
}

fn main() {
    console_error_panic_hook::set_once();
    leptos::mount::mount_to_body(App);
}

#[component]
fn App() -> impl IntoView {
    let (view, set_view) = create_signal("health");
    let (status, set_status) = create_signal(Value::Null);
    let (plans, set_plans) = create_signal(Vec::<Value>::new());
    let (selected, set_selected) = create_signal(Value::Null);
    let (models, set_models) = create_signal(Vec::<Value>::new());
    let (profiles, set_profiles) = create_signal(Value::Null);
    let (pending, set_pending) = create_signal(None::<(String, String, String)>);
    let (message, set_message) = create_signal(String::new());

    // Poll status every 2 s (supervisor itself polls the engine at 1 s).
    let _interval = gloo_timers::callback::Interval::new(2000, move || {
        let set = set_status;
        leptos::task::spawn_local(async move {
            if let Some(v) = fetch_json("/admin/v1/status").await {
                set.set(v);
            }
        });
    });

    let load_plans = move || {
        leptos::task::spawn_local(async move {
            if let Some(Value::Array(list)) = fetch_json("/admin/v1/admission/plans").await {
                set_plans.set(list);
            }
        });
    };
    load_plans();

    let load_models = move || {
        leptos::task::spawn_local(async move {
            if let Some(v) = fetch_json("/admin/v1/models").await {
                if let Some(Value::Array(list)) = v.get("models") {
                    set_models.set(list.clone());
                }
            }
        });
    };
    load_models();

    let load_profiles = move || {
        leptos::task::spawn_local(async move {
            if let Some(v) = fetch_json("/admin/v1/profiles").await {
                set_profiles.set(v);
            }
        });
    };
    load_profiles();

    let confirm = move |_| {
        let Some((kind, target, _label)) = pending.get_untracked() else { return };
        set_pending.set(None);
        leptos::task::spawn_local(async move {
            let result = match kind.as_str() {
                "load" => post_json(&format!("/admin/v1/models/{target}/load"), Some("{}")).await,
                "unload" => post_json(&format!("/admin/v1/models/{target}/unload"), Some(r#"{"confirm":true}"#)).await,
                "alias" => {
                    let model_id = input_value("alias-model");
                    if model_id.is_empty() {
                        set_message.set("model_id is required".to_string());
                        return;
                    }
                    post_json(
                        &format!("/admin/v1/aliases/{target}"),
                        Some(&format!(r#"{{"model_id":"{model_id}","confirm":true}}"#)),
                    )
                    .await
                }
                _ => None,
            };
            set_message.set(match result {
                Some(v) => format!("{kind} {target}: {}", v),
                None => format!("{kind} {target}: request failed"),
            });
            load_models();
        });
    };

    view! {
        <h1>"okaki console"</h1>
        // Certification banner: always rendered (PM-04).
        <div class=move || format!("banner {}", as_str(&status.get(), &["certification"]))>
            {move || format!("certification: {}", as_str(&status.get(), &["certification"]))}
            {"  ·  version: "}
            {move || as_str(&status.get(), &["version"])}
        </div>
        <nav>
            <button aria-current=move || if view.get() == "health" { Some("page") } else { None }
                    on:click=move |_| set_view.set("health")>"Health"</button>
            <button aria-current=move || if view.get() == "admission" { Some("page") } else { None }
                    on:click=move |_| { set_view.set("admission"); load_plans(); }>"Admission"</button>
            <button aria-current=move || if view.get() == "operations" { Some("page") } else { None }
                    on:click=move |_| { set_view.set("operations"); load_models(); load_profiles(); }>"Operations"</button>
        </nav>
        {move || match view.get() {
            "admission" => view! {
                <h2>"Admission plans"</h2>
                <table>
                    <tr><th>"plan_id"</th><th>"execution_class"</th><th>"limiting_resource"</th><th>""</th></tr>
                    <For each=move || plans.get() key=|plan: &Value| as_str(plan, &["plan_id"]) children=move |plan: Value| {
                        let pid = as_str(&plan, &["plan_id"]);
                        let lr = get(&plan, &["limiting_resource"]).and_then(Value::as_str).unwrap_or("—").to_string();
                        let ec = as_str(&plan, &["execution_class"]);
                        let pid_click = pid.clone();
                        view! {
                            <tr>
                                <td>{pid}</td><td>{ec}</td><td>{lr}</td>
                                <td><button on:click=move |_| {
                                    let pid = pid_click.clone();
                                    leptos::task::spawn_local(async move {
                                        if let Some(v) = fetch_json(&format!("/admin/v1/admission/plans/{pid}")).await {
                                            set_selected.set(v);
                                        }
                                    });
                                }>"Advisories"</button></td>
                            </tr>
                        }
                    } />
                </table>
                {move || if selected.get().is_null() {
                    view! { <p>"Select a plan to render its structured advisories."</p> }.into_any()
                } else {
                    let sel = selected.get();
                    let limiting = get(&sel, &["limiting_resource"]).and_then(Value::as_str).unwrap_or("—").to_string();
                    let advisories: Vec<Value> = sel.get("advisories").and_then(Value::as_array).cloned().unwrap_or_default();
                    let no_advisories = advisories.is_empty();
                    view! {
                        <h3>{format!("Plan {}", as_str(&sel, &["plan_id"]))}</h3>
                        <p>{format!("limiting_resource: {limiting}")}</p>
                        <p>{format!("execution_class: {} · backend: {}", as_str(&sel, &["execution_class"]), as_str(&sel, &["backend"]))}</p>
                        <table>
                            <tr><th>"suggestion_kind"</th><th>"field"</th><th>"target_value"</th><th>"expected_effect"</th><th>"kb_id"</th></tr>
                            {advisories.into_iter().map(|a| {
                                let kb = a.get("kb_id").and_then(Value::as_str).unwrap_or("").to_string();
                                view! {
                                    <tr>
                                        <td>{as_str(&a, &["suggestion_kind"])}</td>
                                        <td>{as_str(&a, &["field"])}</td>
                                        <td>{as_str(&a, &["target_value"])}</td>
                                        <td>{as_str(&a, &["expected_effect"])}</td>
                                        <td>{if kb.is_empty() { view!{ <span>"—"</span> }.into_any() } else { view!{ <a href=format!("/admin/v1/kb/{}", kb)>{kb.clone()}</a> }.into_any() }}</td>
                                    </tr>
                                }
                            }).collect_view()}
                        </table>
                        <p class="error">{if no_advisories { "no advisories" } else { "" }}</p>
                    }.into_any()
                }}
            }.into_any(),
            "operations" => view! {
                <h2>"Operations"</h2>
                <p>{move || message.get()}</p>
                <table>
                    <tr><th>"model_id"</th><th>"format"</th><th>"quantization"</th><th>"aliases"</th><th>""</th></tr>
                    <For each=move || models.get() key=|m: &Value| as_str(m, &["model_id"]) children=move |m: Value| {
                        let mid = as_str(&m, &["model_id"]);
                        let aliases: Vec<String> = m.get("aliases").and_then(Value::as_array).map(|a| a.iter().filter_map(Value::as_str).map(str::to_string).collect()).unwrap_or_default();
                        let mid_load = mid.clone(); let mid_unload = mid.clone();
                        view! {
                            <tr>
                                <td>{mid}</td>
                                <td>{as_str(&m, &["format"])}</td>
                                <td>{as_str(&m, &["quantization"])}</td>
                                <td>{aliases.join(", ")}</td>
                                <td>
                                    <button on:click=move |_| set_pending.set(Some(("load".into(), mid_load.clone(), format!("Load {mid_load}"))))>"Load"</button>
                                    <button on:click=move |_| set_pending.set(Some(("unload".into(), mid_unload.clone(), format!("Unload {mid_unload} (destructive)"))))>"Unload"</button>
                                </td>
                            </tr>
                        }
                    } />
                </table>
                <h3>"Alias switch"</h3>
                <label>"alias: " <input id="alias-name" type="text" /></label>
                <label>" model_id: " <input id="alias-model" type="text" /></label>
                <button on:click=move |_| {
                    let alias = input_value("alias-name");
                    if !alias.is_empty() {
                        set_pending.set(Some(("alias".into(), alias.clone(), format!("Switch alias {alias}"))));
                    }
                }>"Switch"</button>
                <h3>"Profiles / allowlist"</h3>
                {move || {
                    let p = profiles.get();
                    if p.is_null() {
                        view! { <p>"Profiles are served by PR-075..077 (RT-QI-001..009)."</p> }.into_any()
                    } else {
                        let names: Vec<String> = p.get("profiles").and_then(Value::as_array).map(|a| a.iter().filter_map(|x| x.get("name").and_then(Value::as_str)).map(str::to_string).collect()).unwrap_or_default();
                        let allow = p.get("allowlist").cloned().unwrap_or(Value::Null);
                        let prohibited: Vec<String> = p.get("prohibited_fields").and_then(Value::as_array).map(|a| a.iter().filter_map(Value::as_str).map(str::to_string).collect()).unwrap_or_default();
                        view! {
                            <p>{format!("profiles: {}", names.join(", "))}</p>
                            <p>{format!("allowlist: revision={} entries={}", allow.get("revision").map(|v| v.to_string()).unwrap_or_default(), allow.get("entries").and_then(Value::as_array).map(|a| a.len().to_string()).unwrap_or_default())}</p>
                            <p>{format!("prohibited_fields (never allowlistable, RT-QI-005): {}", prohibited.join(", "))}</p>
                        }.into_any()
                    }
                }}
                <h3>"Diagnostics export"</h3>
                <p>"Diagnostics export is served by PR-079 (M12); this panel wires the export call once exposed."</p>
                <h3>"Audit query"</h3>
                <p>"Audit query is served by PR-080 (M12); this panel wires the query once exposed."</p>
            }.into_any(),
            _ => view! {
                <h2>"Health / status"</h2>
                <table>
                    <tr><th>"field"</th><th>"value"</th></tr>
                    <tr><td>"ready"</td><td>{move || as_bool(&status.get(), &["ready"]).to_string()}</td></tr>
                    <tr><td>"engine.phase"</td><td>{move || as_str(&status.get(), &["engine", "phase"])}</td></tr>
                    <tr><td>"engine.pid"</td><td>{move || match get(&status.get(), &["engine", "pid"]) { Some(v) => v.to_string(), None => "—".into() }}</td></tr>
                    <tr><td>"engine.port"</td><td>{move || as_u64(&status.get(), &["engine", "port"]).to_string()}</td></tr>
                    <tr><td>"engine.vram_holder"</td><td>{move || match get(&status.get(), &["engine", "vram_holder"]) { Some(v) => v.to_string(), None => "—".into() }}</td></tr>
                    <tr><td>"engine.snapshot_age_ms"</td><td>{move || as_u64(&status.get(), &["engine", "snapshot_age_ms"]).to_string()}</td></tr>
                    <tr><td>"engine.snapshot_fresh"</td><td>{move || as_bool(&status.get(), &["engine", "snapshot_fresh"]).to_string()}</td></tr>
                </table>
                <h3>"Quarantine (EE-02)"</h3>
                <p>{move || format!("quarantined: {} · restart_count: {} · last_error_code: {} · quarantine_reason: {}",
                    as_bool(&status.get(), &["engine", "quarantined"]),
                    as_u64(&status.get(), &["engine", "restart_count"]),
                    match get(&status.get(), &["engine", "last_error_code"]) { Some(v) => v.to_string(), None => "—".into() },
                    match get(&status.get(), &["engine", "quarantine_reason"]) { Some(v) => v.to_string(), None => "—".into() })}</p>
                <p>{move || match get(&status.get(), &["engine", "last_crash"]) {
                    Some(c) => format!("last_crash: kind={} code={} exit_code={} unix_ms={}",
                        as_str(c, &["kind"]), as_str(c, &["code"]),
                        c.get("exit_code").map(|v| v.to_string()).unwrap_or_default(),
                        as_u64(c, &["unix_ms"])),
                    None => "last_crash: none".to_string(),
                }}</p>
            }.into_any(),
        }}
        {move || pending.get().map(|(_, _, label)| {
            view! {
                <dialog open=true>
                    <p>{label}</p>
                    <p>"Confirm this operation? Destructive or security-sensitive operations require explicit confirmation (RT-ADMGT-003)."</p>
                    <button on:click=confirm>"Confirm"</button>
                    <button on:click=move |_| set_pending.set(None)>"Cancel"</button>
                </dialog>
            }.into_any()
        }).unwrap_or_else(|| ().into_any())}
    }
}
