"use strict";

const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const { test } = require("node:test");
const assert = require("node:assert/strict");

function loadHome() {
  const commands = [];
  const nodes = new Map();
  const context = {
    console,
    SendWXMessage: (message) => commands.push(JSON.parse(message)),
    $: (selector) => {
      if (!nodes.has(selector)) {
        const node = {
          visible: true,
          hasClass: () => false,
          removeClass() { return this; },
          attr() { return this; },
          show() { this.visible = true; return this; },
          hide() { this.visible = false; return this; }
        };
        nodes.set(selector, node);
      }
      return nodes.get(selector);
    }
  };
  context.window = context;
  vm.createContext(context);
  vm.runInContext(fs.readFileSync(path.join(__dirname, "home.js"), "utf8"), context);
  return { home: context, commands, nodes };
}

test("primary Home login and logout request Errant3D, not Orca Cloud", () => {
  const { home, commands } = loadHome();
  home.OnAccountRowClick("orca");
  home.m_OpenAccountMenu = "orca";
  home.OnAccountMenuLogout();
  assert.deepEqual(commands.map((message) => message.command), [
    "homepage_errant3d_login_or_register",
    "homepage_errant3d_logout"
  ]);
});

test("Home requests Errant3D identity and opens its dashboard without an upstream pane", () => {
  const { home, commands } = loadHome();
  home.SendMsg_GetLoginInfo();
  home.GotoCloud();
  assert.deepEqual(commands.map((message) => message.command), [
    "get_errant3d_login_info",
    "homepage_open_errant3d"
  ]);
  assert.equal(home.m_CloudMode, false);
});

test("upstream identity events cannot overwrite the Errant3D account display", () => {
  const { home } = loadHome();
  const identities = [];
  home.SetOrcaLoginInfo = (...identity) => identities.push(identity);
  home.SetOrcaUserOffline = () => identities.push("offline");
  home.HandleStudio({ command: "errant3d_userlogin", data: { avatar: "", name: "Errant3D", account: "12" } });
  home.HandleStudio({ command: "orca_userlogin", data: { avatar: "", name: "Other cloud", account: "99" } });
  home.HandleStudio({ command: "orca_useroffline" });
  home.HandleStudio({ command: "errant3d_useroffline" });
  assert.deepEqual(identities, [["", "Errant3D", "12"], "offline"]);
});

test("Errant3D account panel and optional Bambu login have independent visibility", () => {
  const { home, nodes } = loadHome();
  home.SetBambuUserOffline = () => {};
  home.HandleStudio({ command: "cloud_providers_info", data: { providers: ["errant3d"] } });
  assert.equal(nodes.get("#LeftBoard").visible, true);
  assert.equal(nodes.get("#BambuCloudSection").visible, false);
  home.HandleStudio({ command: "cloud_providers_info", data: { providers: ["errant3d", "bbl"] } });
  assert.equal(nodes.get("#BambuCloudSection").visible, true);
  home.HandleStudio({ command: "cloud_providers_info", data: { providers: [] } });
  assert.equal(nodes.get("#LeftBoard").visible, false);
});
