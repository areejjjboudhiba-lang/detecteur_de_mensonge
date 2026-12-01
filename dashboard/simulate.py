"""Simulateur de l'ESP32 pour tester le dashboard sans Wokwi.
Usage : python simulate.py            (calme 20 s / stress 20 s, en boucle)
        python simulate.py 30 15      (calme 30 s / stress 15 s)
Laisser tourner pendant qu'on pose des questions dans le dashboard.
"""
import json, random, sys, time, urllib.request

URL = "http://localhost:5000/api/data"
calm_s = int(sys.argv[1]) if len(sys.argv) > 1 else 20
stress_s = int(sys.argv[2]) if len(sys.argv) > 2 else 20


def send(bpm, gsr, resp, prob, state):
    body = json.dumps({"device": "SIM", "bpm": round(bpm, 1), "gsr": round(gsr, 2),
                       "resp": round(resp, 1), "probability": round(prob, 1), "state": state}).encode()
    req = urllib.request.Request(URL, body, {"Content-Type": "application/json"})
    urllib.request.urlopen(req, timeout=2).read()


print("Simulation lancée (Ctrl+C pour arrêter)")
for i in range(10):                       # fausse calibration de 10 s
    send(70 + random.uniform(-2, 2), 4, 15, 0, "CALIBRATION"); time.sleep(1)
while True:
    for label, dur in (("CALME", calm_s), ("STRESS", stress_s)):
        print("Phase", label, dur, "s")
        for _ in range(dur):
            if label == "CALME":
                send(70 + random.uniform(-3, 3), 4 + random.uniform(-.3, .3), 15 + random.uniform(-1, 1),
                     random.uniform(3, 18), "CALME")
            else:
                send(105 + random.uniform(-4, 4), 9 + random.uniform(-.5, .5), 30 + random.uniform(-2, 2),
                     random.uniform(65, 90), "STRESS")
            time.sleep(1)