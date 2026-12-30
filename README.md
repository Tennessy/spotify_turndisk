# Spotify Tourne-Disque (ESP32-S3 AMOLED 1.43")

Télécommande Spotify en forme de mini tourne-disque basée sur la carte **Waveshare ESP32-S3-Touch-AMOLED-1.43** (466×466, ESP32-S3R8, 8 Mo PSRAM, 16 Mo Flash) et **ESP-IDF**.

## Fonctionnalités
- **Disque vinyle animé** : affiche la pochette de la chanson en cours en plein écran circulaire et tourne lentement pendant la lecture ; s'arrête immédiatement en pause.
- **Contrôles tactiles** :
  - **Tap** : Play / Pause
  - **Swipe gauche** : Piste suivante
  - **Swipe droite** : Piste précédente
  - **Appui long** : Ouvre le menu de configuration (*Changer compte Spotify*, *Changer de Wi-Fi*, *Retour*)
- **Configuration Wi-Fi sans PC (Portail Captif)** : si aucun Wi-Fi n'est configuré (ou via le menu), l'ESP32 démarre le point d'accès `TourneDisque-Setup` avec QR code Wi-Fi + portail web (`192.168.4.1`) permettant de scanner les réseaux et saisir le mot de passe.
- **Authentification Spotify OAuth 2.0 PKCE par QR code** : utilise une page statique HTTPS hébergée sur GitHub Pages (`docs/callback.html`) qui renvoie automatiquement le code d'autorisation à l'ESP32 sur le réseau local. Si le token est absent, expiré ou révoqué, le QR code s'affiche automatiquement.

---

## 1. Déployer la page de redirection GitHub Pages
1. Crée un dépôt GitHub pour ce projet et pousse le code (y compris `docs/callback.html`).
2. Dans **Settings → Pages** du dépôt GitHub :
   - **Source** : `Deploy from a branch`
   - **Branch** : `main` — dossier `/docs`
3. Note l'URL générée, par exemple :
   `https://<ton-pseudo>.github.io/spotify_tourne_disque/callback.html`

## 2. Créer l'application Spotify Developer
1. Va sur le [Spotify Developer Dashboard](https://developer.spotify.com/dashboard) et crée une nouvelle application.
2. Dans **Redirect URIs**, ajoute exactement ton URL GitHub Pages :
   `https://<ton-pseudo>.github.io/spotify_tourne_disque/callback.html`
3. Coche **Web API** dans les APIs utilisées.
4. Copie le **Client ID** (aucun Client Secret n'est nécessaire grâce à PKCE).
5. *(Optionnel pour changer de compte)* Dans **User Management**, ajoute les adresses email Spotify des autres comptes autorisés à utiliser le tourne-disque.

## 3. Installer ESP-IDF (Windows)
1. Télécharge et installe **ESP-IDF v5.4** (ou v5.3+) via l'[ESP-IDF Windows Installer](https://dl.espressif.com/dl/esp-idf/) (ou via l'extension officielle **ESP-IDF** dans VS Code).
2. Ouvre un terminal **ESP-IDF PowerShell** dans ce dossier (`h:\dev\spotify_tourne_disque`).

## 4. Configurer et compiler
```powershell
# Sélectionner la cible ESP32-S3
idf.py set-target esp32s3

# (Optionnel) Pré-remplir le Client ID, la Redirect URI et vérifier le pinout de la carte
idf.py menuconfig
# -> "Spotify Tourne-Disque Configuration"

# Compiler, flasher et ouvrir le moniteur série
idf.py build flash monitor
```

> **Vérification du pinout matériel** : les broches par défaut dans `main/Kconfig.projbuild` correspondent à la carte **Waveshare ESP32-S3-Touch-AMOLED-1.43** standard (QSPI SCLK=10, D0..D3=11..14, CS=9, RST=21, EN=42 ; I2C Touch SDA=47, SCL=48). Si tu possèdes la variante **1.43C** ou une révision différente, il suffira d'ajuster ces GPIO dans `idf.py menuconfig` sans modifier le code C.

---

## Architecture du code
- [`docs/callback.html`](docs/callback.html) : relais statique HTTPS GitHub Pages → IP locale ESP32.
- [`main/app_config.c`](main/app_config.c) : persistance NVS (Wi-Fi, Client ID, Redirect URI, Refresh Token).
- [`main/dns_captive.c`](main/dns_captive.c) : serveur DNS UDP port 53 pour le portail captif SoftAP.
- [`main/wifi_manager.c`](main/wifi_manager.c) : gestion STA / SoftAP (`APSTA`) et scan Wi-Fi.
- [`main/web_portal.c`](main/web_portal.c) : serveur HTTP local (config Wi-Fi + `/auth` PKCE + `/callback`).
- [`main/spotify_client.c`](main/spotify_client.c) : client HTTPS Spotify (PKCE, refresh auto, polling, contrôles, téléchargement JPEG).
- [`main/display_driver.c`](main/display_driver.c) : driver QSPI AMOLED (SH8601/CO5300) + tactile I2C (FT3168) + `esp_lvgl_port`.
- [`main/ui_manager.c`](main/ui_manager.c) : écrans LVGL v9 (pochette rotative, gestes tactiles, QR codes, menu config).
- [`main/main.c`](main/main.c) : machine à états principale et boucle de polling Spotify.
