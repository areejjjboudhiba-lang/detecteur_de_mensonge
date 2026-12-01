"""Backend Flask - Détecteur de mensonge IoT (ISI Kef 3GLA).
Lancer : pip install -r requirements.txt && python app.py  ->  http://localhost:5000
"""
from collections import deque
from time import time
from flask import Flask, jsonify, request, send_from_directory
from flask_cors import CORS

app = Flask(__name__, static_folder="static")
CORS(app)

points = deque(maxlen=300)          # dernières mesures reçues de l'ESP32
last_seen = 0.0
session = {"active": False, "subject": "", "started": None}
questions = []                      # historique des questions/réponses
current = None                      # question en cours
cmd = {"calibrate": False}          # commande à transmettre à l'ESP32


def close_question():
    """Clôture la question en cours et calcule le verdict (Vérité / Mensonge)."""
    global current
    if not current:
        return
    s = current.pop("samples")
    n = len(s)
    ratio = sum(1 for x in s if x["state"] == "STRESS") / n if n else 0
    avg = sum(x["probability"] for x in s) / n if n else 0
    probs = [x["probability"] for x in s]
    # pic = meilleure moyenne glissante sur 3 mesures consécutives (réaction de quelques secondes)
    peak = max((sum(probs[i:i + 3]) / 3 for i in range(max(n - 2, 0))), default=0)
    if n < 3:
        verdict = "Indéterminé"      # pas assez de mesures reçues pendant la question
    elif peak >= 50 or ratio >= 0.3:
        verdict = "Mensonge"
    else:
        verdict = "Vérité"
    current.update(verdict=verdict, samples_count=n,
                   avg_prob=round(avg, 1), peak_prob=round(peak, 1), stress_ratio=round(ratio * 100), ended=time())
    questions.append(current)
    current = None


@app.get("/")
def index():
    return send_from_directory("static", "index.html")


@app.post("/api/data")
def receive():
    """Reçoit le JSON envoyé par l'ESP32 (1 fois par seconde)."""
    global last_seen
    d = request.get_json(force=True, silent=True) or {}
    d["ts"] = last_seen = time()
    points.append(d)
    if current is not None:
        current["samples"].append(
            {"probability": float(d.get("probability", 0)), "state": d.get("state", "")})
    out = {"ok": True, "calibrate": cmd["calibrate"]}
    cmd["calibrate"] = False
    return jsonify(out)


@app.get("/api/state")
def state():
    return jsonify(
        online=(time() - last_seen) < 4,
        latest=points[-1] if points else None,
        points=list(points)[-90:],
        session=session,
        current=({"text": current["text"], "n": len(current["samples"])} if current else None),
        questions=questions[-50:])


@app.post("/api/session/start")
def start():
    global current
    questions.clear()
    current = None
    session.update(active=True, subject=(request.json or {}).get("subject", "Sujet"), started=time())
    return jsonify(ok=True)


@app.post("/api/session/stop")
def stop():
    close_question()
    session["active"] = False
    return jsonify(ok=True)


@app.post("/api/session/question")
def ask():
    global current
    if not session["active"]:
        return jsonify(error="Démarrez d'abord une session"), 400
    close_question()
    current = {"text": (request.json or {}).get("text", "?"), "started": time(), "samples": []}
    return jsonify(ok=True)


@app.post("/api/session/answer")
def answer():
    close_question()
    return jsonify(ok=True)


@app.post("/api/calibrate")
def calibrate():
    cmd["calibrate"] = True
    return jsonify(ok=True)


if __name__ == "__main__":
    app.run(host="0.0.0.0", port=5000, debug=False)