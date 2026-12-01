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

`python simulate.py` permet d'envoyer des données simulées sans ESP32.
