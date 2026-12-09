'use strict';

const assert = require('node:assert/strict');
const {readFileSync} = require('node:fs');
const {chromium} = require('playwright');

async function main() {
    const config = JSON.parse(readFileSync(0, 'utf8'));
    const browser = await chromium.launch({headless: true});
    try {
        // The integration fixture generates its own CA. The tests in the
        // launcher verify TLS trust separately for each gateway request.
        const page = await browser.newPage({ignoreHTTPSErrors: true, viewport: {width: 860, height: 800}});
        const errors = [], reads = [];
        page.on('pageerror', error => errors.push(error.message));
        page.on('request', request => {
            if (request.url().endsWith('/v1/membership')) reads.push(request.method());
        });
        await page.goto(config.origin + '/identity');
        const submit = page.getByRole('button', {name: 'Read cluster status'});
        const token = page.getByLabel('Security administrator token');
        assert.ok(await page.locator('#snapshot').isHidden());

        async function readWith(value, message) {
            await token.fill(value);
            await submit.click();
            await page.waitForFunction(expected => document.getElementById('status').textContent === expected, message);
            assert.equal(await token.inputValue(), '');
        }

        await readWith(config.admin, 'Committed status loaded.');
        assert.match(await page.locator('#summary').innerText(), new RegExp(config.clusterId));
        assert.match(await page.locator('#summary').innerText(), /Committed credentials/);
        const rows = page.locator('#peers tr');
        assert.equal(await rows.count(), 7);
        assert.match(await rows.nth(0).innerText(), /Voter/);
        const enrolled = await rows.nth(3).innerText();
        assert.match(enrolled, /Outside voter set/);
        assert.match(enrolled, /Active/);
        assert.ok(enrolled.includes(config.fingerprint));
        assert.match(await rows.nth(4).innerText(), /Unconfigured/);
        assert.equal(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth), true);

        await readWith(config.revoked, 'This read requires a security administrator.');
        assert.ok(await page.locator('#snapshot').isHidden());
        assert.equal(await rows.count(), 0);
        await readWith(config.unprivileged, 'This read requires a security administrator.');
        await readWith('bad-token', 'The token is invalid or expired.');
        assert.equal(await page.evaluate(() => localStorage.length + sessionStorage.length), 0);
        assert.deepEqual(reads, ['GET', 'GET', 'GET', 'GET']);
        assert.deepEqual(errors, []);
        console.log('PASS: Chromium identity dashboard reads live quorum status and clears it after authorization denial');
    } finally {
        await browser.close();
    }
}

main().catch(error => {
    console.error(error);
    process.exitCode = 1;
});
