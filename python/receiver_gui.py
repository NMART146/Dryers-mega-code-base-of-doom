"""
ESP32 data receiver: HTTP server + live plot GUI + CSV logging + Excel export.

Run:  python receiver_gui.py
The ESP32 POSTs JSON like {"ms": 1234, "temp": 24.8, "hum": 41.2} to /data.
Every numeric field is plotted automatically. Every sample is appended to a CSV
(crash-safe). Use the "Export to Excel" button to write a .xlsx.
"""
import csv
import logging
import os
import socket
import threading
from datetime import datetime

from flask import Flask, jsonify, request

PORT = 5000
CSV_PATH = "esp32_log.csv"
PLOT_WINDOW = 200  # number of most recent points shown in the plot

# ---------------------------------------------------------------- data store
rows = []                 # list of dicts, one per sample
rows_lock = threading.Lock()
csv_fields = None         # column order, fixed by the first sample
fan_on = False
heater_on = False
motor_on = False
adsorb_power = 30.0
regen_power = 30.0

heater_override = False
heater_override_pct = 0.0
stepper_override = False
stepper_override_sps = 0.0

CFM_ADSORB = 0.0
CFM_REGEN = 0.0
STEPS_PER_SEC = 0.0
HEATER_PCT = 0.0


def add_sample(sample: dict) -> dict:
    """Store a sample in memory and append it to the CSV."""
    global csv_fields, CFM_ADSORB, CFM_REGEN, STEPS_PER_SEC, HEATER_PCT
    row = {"time": datetime.now().isoformat(timespec="milliseconds")}

    # Flattens nested payload dicts (e.g., {"sensor1": {"temp": 24}} -> {"sensor1_temp": 24})
    for key, val in sample.items():
        # Update global variables when flow keys are encountered
        if key == "cfmAdsorb":
            CFM_ADSORB = val
            row[key] = val
        elif key == "cfmRegen":
            CFM_REGEN = val
            row[key] = val
        elif key == "stepsPerSec":
            STEPS_PER_SEC = val
            row[key] = val
        elif key == "heaterPct":
            HEATER_PCT = val
            row[key] = val
        elif isinstance(val, dict):
            for sub_key, sub_val in val.items():
                row[f"{key}_{sub_key}"] = sub_val
        else:
            row[key] = val

    with rows_lock:
        rows.append(row)
        new_file = not os.path.exists(CSV_PATH) or os.path.getsize(CSV_PATH) == 0
        if csv_fields is None:
            csv_fields = list(row.keys())
        with open(CSV_PATH, "a", newline="") as f:
            w = csv.DictWriter(f, fieldnames=csv_fields, extrasaction="ignore")
            if new_file:
                w.writeheader()
            w.writerow(row)
    return row


def export_excel(path: str) -> int:
    import pandas as pd
    with rows_lock:
        df = pd.DataFrame(rows)
    df.to_excel(path, index=False)
    return len(df)


# -------------------------------------------------------------- HTTP server
app = Flask(__name__)
logging.getLogger("werkzeug").setLevel(logging.ERROR)


@app.route("/data", methods=["POST"])
def receive():
    payload = request.get_json(silent=True)
    if not isinstance(payload, dict):
        return jsonify(error="expected a JSON object"), 400
    add_sample(payload)
    return jsonify(
        ok=True,
        fan_on=fan_on,
        heater_on=heater_on,
        motor_on=motor_on,
        adsorb_power=adsorb_power,
        regen_power=regen_power,
        heater_override=heater_override,
        heater_override_pct=heater_override_pct,
        stepper_override=stepper_override,
        stepper_override_sps=stepper_override_sps,
    ), 200


@app.route("/", methods=["GET"])
def index():
    with rows_lock:
        n = len(rows)
    return f"ESP32 receiver running. {n} samples received."


def start_server():
    threading.Thread(
        target=lambda: app.run(host="0.0.0.0", port=PORT, threaded=True),
        daemon=True,
    ).start()


def local_ip() -> str:
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("8.8.8.8", 80))
        return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        s.close()


# --------------------------------------------------------------------- GUI
def run_gui():
    import os
    import tkinter as tk
    from datetime import datetime
    from tkinter import filedialog, messagebox, ttk

    import matplotlib

    matplotlib.use("TkAgg")
    from matplotlib.backends.backend_tkagg import FigureCanvasTkAgg
    from matplotlib.figure import Figure

    root = tk.Tk()
    root.title("ESP32 Sensor Monitor & PID Controller")
    root.geometry("1100x750")
    root.minsize(900, 600)

    # Use a modern TTK theme
    style = ttk.Style()
    style.theme_use("clam")

    # Main Grid Layout: Left Control Panel (Fixed Width) | Right Plots (Expandable)
    main_container = ttk.Frame(root, padding=10)
    main_container.pack(fill="both", expand=True)

    sidebar = ttk.Frame(main_container, width=280)
    sidebar.pack(side="left", fill="y", padx=(0, 10))

    plot_frame = ttk.Frame(main_container)
    plot_frame.pack(side="right", fill="both", expand=True)

    # -------------------------------------------------------------
    # 1. CONNECTION & READOUT STATUS
    # -------------------------------------------------------------
    info_frame = ttk.LabelFrame(sidebar, text=" System Status ", padding=10)
    info_frame.pack(fill="x", pady=(0, 10))

    ip = local_ip()
    ttk.Label(
        info_frame,
        text=f"Server: http://{ip}:{PORT}/data",
        font=("Segoe UI", 8, "italic"),
        wraplength=240,
    ).pack(anchor="w")

    status = tk.StringVar(value="Waiting for data...")
    ttk.Label(
        info_frame, textvariable=status, font=("Segoe UI", 9), wraplength=240
    ).pack(anchor="w", pady=(4, 0))

    latest = tk.StringVar(value="No data")
    # ttk.Label(
    #     info_frame,
    #     textvariable=latest,
    #     font=("Segoe UI", 9, "bold"),
    #     foreground="#1f77b4",
    #     wraplength=240,
    # ).pack(anchor="w", pady=(6, 0))

    # -------------------------------------------------------------
    # 2. NUMERIC PARAMETERS (kP, kI, Fan Power, Water Target) AND MANUAL ACTUATOR CONTROLS (Fan, Motor, Heater, All Off)
    # -------------------------------------------------------------
    param_frame = ttk.LabelFrame(sidebar, text=" Control Inputs ", padding=10)
    param_frame.pack(fill="x", pady=(0, 10))

    kp_var = tk.StringVar(value="1.0")
    ki_var = tk.StringVar(value="0.1")
    adsorb_power_var = tk.StringVar(value="30")
    regen_power_var = tk.StringVar(value="30")
    water_var = tk.StringVar(value="7.0")

    # StringVars for live CFM telemetry readouts
    cfm_adsorb_var = tk.StringVar(value=f"{CFM_ADSORB:.2f}")
    cfm_regen_var = tk.StringVar(value=f"{CFM_REGEN:.2f}")
    steps_sec_var = tk.StringVar(value=f"{STEPS_PER_SEC:.2f}")
    heater_pct_var = tk.StringVar(value=f"{HEATER_PCT:.2f}")

    # Tkinter BooleanVars initialized from the outer/global boolean state
    fan_var = tk.BooleanVar(value=fan_on)
    motor_var = tk.BooleanVar(value=motor_on)
    heater_var = tk.BooleanVar(value=heater_on)
    heater_ovr_var = tk.BooleanVar(value=heater_override)
    heater_ovr_pct_var = tk.StringVar(value="0")
    stepper_ovr_var = tk.BooleanVar(value=stepper_override)
    stepper_ovr_sps_var = tk.StringVar(value="0")

    def sync_states():
        """Updates outer variables and UI labels based on toggle state."""
        global fan_on, motor_on, heater_on, adsorb_power, regen_power
        global heater_override, heater_override_pct, stepper_override, stepper_override_sps
        fan_on = fan_var.get()
        motor_on = motor_var.get()
        heater_on = heater_var.get()

        # Convert text-field values to numbers; keep the old value if invalid
        try:
            adsorb_power = max(0.0, min(100.0, float(adsorb_power_var.get())))
        except ValueError:
            pass
        try:
            regen_power = max(0.0, min(100.0, float(regen_power_var.get())))
        except ValueError:
            pass
        
        heater_override = heater_ovr_var.get()
        stepper_override = stepper_ovr_var.get()
        try:
            heater_override_pct = max(0.0, min(100.0, float(heater_ovr_pct_var.get())))
        except ValueError:
            pass
        try:
            stepper_override_sps = max(0.0, float(stepper_ovr_sps_var.get()))
        except ValueError:
            pass

        btn_fan.config(text=f"Fan: {'ON 🟢' if fan_on else 'OFF ⚪'}")
        btn_motor.config(text=f"Motor: {'ON 🟢' if motor_on else 'OFF ⚪'}")
        btn_heater.config(text=f"Heater: {'ON 🟢' if heater_on else 'OFF ⚪'}")

    # Grid alignment for parameters
    fields = [
        # ("kP (Proportional):", kp_var), # Commented out: not needed for now, if we have extra time later, will add back
        # ("kI (Integral):", ki_var),
        # ("Target Water/Day (L):", water_var),
        ("Adsorb Chamber Fan Power:", adsorb_power_var),
        ("Regeneration Chamber Fan Power:", regen_power_var),
    ]

    for idx, (label_text, var) in enumerate(fields):
        ttk.Label(param_frame, text=label_text).grid(
            row=idx, column=0, sticky="w", pady=4
        )
        ttk.Entry(param_frame, textvariable=var, width=10, justify="right").grid(
            row=idx, column=1, sticky="e", pady=4, padx=(8, 0)
        )

    # --- Live CFM Displays (Under Text Fields) ---
    row_offset = len(fields)

    ttk.Label(param_frame, text="Live Adsorb Flow (CFM):", font=("Helvetica", 9, "bold")).grid(
        row=row_offset, column=0, sticky="w", pady=(8, 2)
    )
    ttk.Label(param_frame, textvariable=cfm_adsorb_var, font=("Helvetica", 9, "bold"), foreground="#007ACC").grid(
        row=row_offset, column=1, sticky="e", pady=(8, 2), padx=(8, 0)
    )

    ttk.Label(param_frame, text="Live Regen Flow (CFM):", font=("Helvetica", 9, "bold")).grid(
        row=row_offset + 1, column=0, sticky="w", pady=2
    )
    ttk.Label(param_frame, textvariable=cfm_regen_var, font=("Helvetica", 9, "bold"), foreground="#007ACC").grid(
        row=row_offset + 1, column=1, sticky="e", pady=2, padx=(8, 0)
    )

    ttk.Label(param_frame, text="Live Steps/Sec:", font=("Helvetica", 9, "bold")).grid(
        row=row_offset + 2, column=0, sticky="w", pady=2
    )
    ttk.Label(param_frame, textvariable=steps_sec_var, font=("Helvetica", 9, "bold"), foreground="#007ACC").grid(
        row=row_offset + 2, column=1, sticky="e", pady=2, padx=(8, 0)
    )

    ttk.Label(param_frame, text="Live Heater %:", font=("Helvetica", 9, "bold")).grid(
        row=row_offset + 3, column=0, sticky="w", pady=2
    )
    ttk.Label(param_frame, textvariable=heater_pct_var, font=("Helvetica", 9, "bold"), foreground="#007ACC").grid(
        row=row_offset + 3, column=1, sticky="e", pady=2, padx=(8, 0)
    )

    def do_send_params():
        # Place code here to transmit parameters to ESP32
        sync_states()
        # messagebox.showinfo(
        #     "Parameters Updated",
        #     f"Sent Parameters:\nkP: {kp_var.get()}\nkI: {ki_var.get()}\nAdsorb Power: {adsorb_power_var.get()}\nRegeneration Power: {regen_power_var.get()}\nWater/Day: {water_var.get()}",
        # )

    ttk.Button(
        param_frame, text="Update Parameters", command=do_send_params
    ).grid(row=row_offset + 4, column=0, columnspan=2, pady=(10, 0), sticky="ew")

    actuator_frame = ttk.LabelFrame(sidebar, text=" Actuator Controls ", padding=10)
    actuator_frame.pack(fill="x", pady=(0, 10))

    def toggle_fan():
        fan_var.set(not fan_var.get())
        sync_states()

    def toggle_motor():
        motor_var.set(not motor_var.get())
        sync_states()

    def toggle_heater():
        heater_var.set(not heater_var.get())
        sync_states()

    def do_all_off():
        fan_var.set(False)
        motor_var.set(False)
        heater_var.set(False)
        sync_states()

    btn_fan = ttk.Button(actuator_frame, text="", command=toggle_fan)
    btn_fan.pack(fill="x", pady=2)

    btn_motor = ttk.Button(actuator_frame, text="", command=toggle_motor)
    btn_motor.pack(fill="x", pady=2)

    btn_heater = ttk.Button(actuator_frame, text="", command=toggle_heater)
    btn_heater.pack(fill="x", pady=2)

    btn_all_off = ttk.Button(
        actuator_frame, text="⚡ ALL OFF", command=do_all_off
    )
    btn_all_off.pack(fill="x", pady=(8, 0))

    ovr_frame = ttk.LabelFrame(sidebar, text=" Manual Overrides ", padding=10)
    ovr_frame.pack(fill="x", pady=(0, 10))

    ttk.Checkbutton(
        ovr_frame, text="Override auto heater control %",
        variable=heater_ovr_var, command=sync_states,
    ).grid(row=0, column=0, columnspan=2, sticky="w")
    ttk.Label(ovr_frame, text="Heater %:").grid(row=1, column=0, sticky="w", pady=4)
    ttk.Entry(ovr_frame, textvariable=heater_ovr_pct_var, width=10, justify="right").grid(
        row=1, column=1, sticky="e", padx=(8, 0))

    ttk.Checkbutton(
        ovr_frame, text="Override auto stepper speed control",
        variable=stepper_ovr_var, command=sync_states,
    ).grid(row=2, column=0, columnspan=2, sticky="w", pady=(8, 0))
    ttk.Label(ovr_frame, text="Steps/sec:").grid(row=3, column=0, sticky="w", pady=4)
    ttk.Entry(ovr_frame, textvariable=stepper_ovr_sps_var, width=10, justify="right").grid(
        row=3, column=1, sticky="e", padx=(8, 0))

    ttk.Button(ovr_frame, text="Apply Overrides", command=sync_states).grid(
        row=4, column=0, columnspan=2, pady=(6, 0), sticky="ew")

    # Initialize button text on GUI load
    sync_states()

    # -------------------------------------------------------------
    # 3. ACTIONS & CONTROLS (Pause, Export, Clear, Abort)
    # -------------------------------------------------------------
    actions_frame = ttk.LabelFrame(sidebar, text=" Actions ", padding=10)
    actions_frame.pack(fill="x", pady=(0, 10))

    paused = tk.BooleanVar(value=False)

    def do_export():
        path = filedialog.asksaveasfilename(
            defaultextension=".xlsx",
            filetypes=[("Excel workbook", "*.xlsx")],
            initialfile=f"esp32_data_{datetime.now():%Y%m%d_%H%M%S}.xlsx",
        )
        if not path:
            return
        try:
            n = export_excel(path)
            messagebox.showinfo("Exported", f"Wrote {n} rows to\n{path}")
        except Exception as e:
            messagebox.showerror("Export failed", str(e))

    def do_clear():
        if messagebox.askyesno(
            "Clear Data", "Clear in-memory data? (CSV file is retained)"
        ):
            with rows_lock:
                rows.clear()

    ttk.Checkbutton(actions_frame, text="Pause Graphs", variable=paused).pack(
        anchor="w", pady=(0, 6)
    )
    ttk.Button(
        actions_frame, text="Export to Excel", command=do_export
    ).pack(fill="x", pady=2)
    ttk.Button(actions_frame, text="Clear Plot Memory", command=do_clear).pack(
        fill="x", pady=2
    )

    # -------------------------------------------------------------
    # 4. TRIPLE SUBPLOT CANVAS (Temp, Pressure, Humidity)
    # -------------------------------------------------------------
    fig = Figure(figsize=(8, 7), dpi=100)
    fig.subplots_adjust(
        hspace=0.35, left=0.08, right=0.96, top=0.96, bottom=0.07
    )

    # Create 3 subplots sharing the X axis
    ax_temp, ax_press, ax_hum = fig.subplots(3, 1, sharex=True)
    
    # Sensor key under the graphs (colors match sensor_colors in refresh())
    key_frame = ttk.Frame(plot_frame)
    key_frame.pack(side="bottom", fill="x", pady=(4, 0))

    key_items = [
        ("#1f77b4", "Sensor 1: top sensor, before wheels"),
        ("#ff7f0e", "Sensor 2: top sensor, after wheels"),
        ("#2ca02c", "Sensor 3: bottom sensor, after heater"),
    ]
    for color, text in key_items:
        item = ttk.Frame(key_frame)
        item.pack(side="left", padx=(0, 16))
        ttk.Label(item, text="━━", foreground=color,
                  font=("Segoe UI", 10, "bold")).pack(side="left")
        ttk.Label(item, text=text, font=("Segoe UI", 9)).pack(side="left", padx=(2, 0))

    canvas = FigureCanvasTkAgg(fig, master=plot_frame)
    canvas.get_tk_widget().pack(fill="both", expand=True)

    def refresh():
        def fmt(v):
            try:
                return f"{float(v):.2f}"
            except (TypeError, ValueError):
                return "--"

        cfm_adsorb_var.set(fmt(CFM_ADSORB))
        cfm_regen_var.set(fmt(CFM_REGEN))
        steps_sec_var.set(fmt(STEPS_PER_SEC))
        heater_pct_var.set(fmt(HEATER_PCT))

        with rows_lock:
            snap = rows[-PLOT_WINDOW:]
            total = len(rows)

        if snap:
            last = snap[-1]
            status.set(f"Total Samples: {total} | Last update: {last.get('time', 'N/A')}")

            # Display formatted telemetry keys in side text
            sensor_readings = {}
            for k, v in last.items():
                if k in ("time", "ms") or not isinstance(v, (int, float)):
                    continue
                parts = k.split("_", 1)
                s_name = parts[0] if len(parts) > 1 else "data"
                metric = parts[1] if len(parts) > 1 else k
                sensor_readings.setdefault(s_name, []).append(f"{metric}:{v}")

            readout_lines = [
                f"[{s.upper()}] " + ", ".join(items)
                for s, items in sensor_readings.items()
            ]
            latest.set("\n".join(readout_lines) if readout_lines else "No numerical data")

            if not paused.get():
                ax_temp.clear()
                ax_press.clear()
                ax_hum.clear()

                x_range = range(len(snap))

                # Helper function to dynamically locate matching data key
                def find_key(target):
                    for k in last.keys():
                        if target.lower() in k.lower() and isinstance(
                            last[k], (int, float)
                        ):
                            return k
                    return None

                sensor_colors = {
                    "sensor1": "#1f77b4",  # Blue
                    "sensor2": "#ff7f0e",  # Orange
                    "sensor3": "#2ca02c",  # Green
                }
                fallback_colors = ["#d62728", "#9467bd", "#8c564b", "#e377c2"]

                # Collect ALL matching sensor keys present in the data
                all_keys = [
                    k for k, v in last.items()
                    if k not in ("time", "ms") and isinstance(v, (int, float))
                ]
                temp_keys = [k for k in all_keys if "temp" in k.lower()]
                press_keys = [k for k in all_keys if "press" in k.lower()]
                hum_keys = [k for k in all_keys if "hum" in k.lower()]

                def get_color(key, idx):
                    sensor_prefix = key.split("_")[0].lower()
                    return sensor_colors.get(sensor_prefix, fallback_colors[idx % len(fallback_colors)])

                def format_label(key):
                    parts = key.split("_")
                    return f"{parts[0].capitalize()} ({parts[1]})" if len(parts) == 2 else key

                # Subplot 1: Temperature
                for i, k in enumerate(temp_keys):
                    ax_temp.plot(
                        x_range,
                        [r.get(k, 0) for r in snap],
                        color=get_color(k, i),
                        label=format_label(k),
                        linewidth=1.5,
                    )
                ax_temp.set_ylabel("Temp (°C)")
                ax_temp.grid(True, linestyle="--", alpha=0.5)
                if temp_keys:
                    ax_temp.legend(loc="upper left", fontsize=8)

                # Subplot 2: Pressure
                for i, k in enumerate(press_keys):
                    ax_press.plot(
                        x_range,
                        [r.get(k, 0) for r in snap],
                        color=get_color(k, i),
                        label=format_label(k),
                        linewidth=1.5,
                    )
                ax_press.set_ylabel("Pressure (Pa)")
                ax_press.grid(True, linestyle="--", alpha=0.5)
                if press_keys:
                    ax_press.legend(loc="upper left", fontsize=8)

                # Subplot 3: Humidity
                for i, k in enumerate(hum_keys):
                    ax_hum.plot(
                        x_range,
                        [r.get(k, 0) for r in snap],
                        color=get_color(k, i),
                        label=format_label(k),
                        linewidth=1.5,
                    )
                ax_hum.set_ylabel("Humidity (%)")
                ax_hum.grid(True, linestyle="--", alpha=0.5)
                if hum_keys:
                    ax_hum.legend(loc="upper left", fontsize=8)

                canvas.draw_idle()

        root.after(500, refresh)

    refresh()
    root.mainloop()


if __name__ == "__main__":
    start_server()
    print(f"Listening on http://{local_ip()}:{PORT}/data")
    run_gui()
