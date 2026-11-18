# Changelog

## Non publié

### Ajouté
- Page **Satellite virtuel** (`/satellite`) : réglage des températures Confort,
  Réduit, Hors Gel et du supplément Boost, choix du mode, saisie de la
  température ambiante et état en direct (consigne, régime, mode, ambiante,
  dérogation et échéance, dernier envoi radio), rafraîchi sans rechargement.
- API `GET`/`POST /api/satellite` (JSON ou formulaire), avec authentification
  HTTP Basic (mot de passe du portail) pour les scripts et passerelles de capteurs.
- Lien vers la page depuis le tableau de bord lorsqu'une zone utilise un
  satellite virtuel.
- État « MQTT désactivé » lorsque l'hôte MQTT est vide.

### Modifié
- Les commandes MQTT de températures et la page partagent les fonctions
  `Zone::appliquerTemperatures()`, `appliquerTemperatureBoost()` et
  `appliquerTemperatureAmbiante()`. Les valeurs hors bornes, hors pas de 0,5 °C
  ou qui inverseraient Hors Gel ≤ Réduit ≤ Confort sont refusées au lieu d'être
  bornées.
