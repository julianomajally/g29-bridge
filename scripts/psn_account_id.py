#!/usr/bin/env python3
"""Get the PSN account ID needed to pair Remote Play.

Same method as chiaki-ng's official scripts/psn-account-id.py (Sony's own Remote Play login page),
but quiet: the access token is used once in memory and never printed or written to disk.
Prints only the account ID (base64) on stdout; everything else goes to stderr.
"""
import base64, subprocess, sys
from urllib.parse import urlparse, parse_qs, quote
import requests

CLIENT_ID = "ba495a24-818c-472b-b12d-ff231c1b5745"   # Sony's Remote Play Windows client (public, same as chiaki-ng)
CLIENT_SECRET = "mvaiZkRsAsI1IBkY"
REDIRECT = "https://remoteplay.dl.playstation.net/remoteplay/redirect"
LOGIN_URL = ("https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/authorize?service_entity=urn:service-entity:psn"
             "&response_type=code&client_id={}&redirect_uri={}&scope=psn:clientapp&request_locale=en_US&ui=pr"
             "&service_logo=ps&layout_type=popup&smcid=remoteplay&prompt=always&PlatformPrivacyWs1=minimal&").format(CLIENT_ID, REDIRECT)
TOKEN_URL = "https://auth.api.sonyentertainmentnetwork.com/2.0/oauth/token"

def say(*a): print(*a, file=sys.stderr, flush=True)

say("\nA PlayStation sign-in page opens in your browser.")
say("Sign in with the SAME account that is logged in on the PS5.")
say("When the page only shows the word \"redirect\", copy the whole address from the address bar and paste it here.\n")
subprocess.run(["open", LOGIN_URL])
say("Paste the address, then Enter:")
url = input().strip()
code = parse_qs(urlparse(url).query).get("code", [""])[0]
if not code:
    say("That address has no code in it. Start again."); sys.exit(1)
auth = requests.auth.HTTPBasicAuth(CLIENT_ID, CLIENT_SECRET)
r = requests.post(TOKEN_URL, auth=auth, headers={"Content-Type": "application/x-www-form-urlencoded"},
                  data="grant_type=authorization_code&code={}&redirect_uri={}&".format(code, REDIRECT).encode("ascii"), timeout=30)
if r.status_code != 200 or "access_token" not in r.json():
    say("Sony refused the code (status {}). Codes work once and expire fast: start again.".format(r.status_code)); sys.exit(1)
info = requests.get(TOKEN_URL + "/" + quote(r.json()["access_token"]), auth=auth, timeout=30)
if info.status_code != 200 or "user_id" not in info.json():
    say("Could not read the account information (status {}).".format(info.status_code)); sys.exit(1)
print(base64.b64encode(int(info.json()["user_id"]).to_bytes(8, "little")).decode())
