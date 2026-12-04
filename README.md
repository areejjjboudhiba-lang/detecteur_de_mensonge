# detecteur_de_mensonge
Un détecteur de mensonges, scientifiquement appelé polygraphe, est un appareil qui mesure les réactions physiques involontaires d'une personne pendant qu'elle répond à des questions. Son objectif est d'évaluer le niveau de stress pour tenter de déterminer si le sujet dit la vérité ou non.

## Structure du projet

- `esp32/` : code de l'ESP32 (`sketch.ino`) et simulation Wokwi (`diagram.json`)
- `dashboard/` : backend Flask + tableau de bord web
- `docs/` : cahier des charges, rapport technique et présentation

## Lancer le tableau de bord

```bash
cd dashboard
pip install -r requirements.txt
python app.py   # http://localhost:5000
```

Sans ESP32 ni Wokwi, deux options :

- `python app.py --demo` : simulateur intégré (bouton « Simuler un pic de stress » dans le dashboard)
- `python simulate.py 20 20` dans un second terminal : envoie des mesures simulées au serveur

## Utiliser Wokwi avec le dashboard

Wokwi ne peut pas joindre `localhost`. Exposer le serveur avec ngrok :

```bash
ngrok http 5000 --url https://VOTRE-DOMAINE.ngrok-free.dev
```

Puis mettre `https://VOTRE-DOMAINE.ngrok-free.dev/api/data` dans `SERVER_URL` de `esp32/sketch.ino`.
Ouvrir le dashboard sur `http://localhost:5000`.

