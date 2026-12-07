// Demo page logic. Matching is done by the C++ engine (ome.wasm); this file
// sends orders, reads back the events and renders them. The engine interface is
// described in web/ome_web.h.

(function () {
  'use strict';

  var BUY = 0, SELL = 1;
  var LIMIT = 0, IOC = 1, MARKET = 2;
  var ACCEPTED = 0, REJECTED = 1, TRADE = 2, CANCELLED = 3, MODIFIED = 4;

  var FIRST_SIMULATED_ID = 1000000;  // smaller IDs are user orders
  var LEVELS = 12;                   // price levels shown on each side
  var TICK_MS = 125;                 // simulation tick
  var WARM_UP_STEPS = 1500;          // simulated commands run before first paint
  var MAX_TAPE_ROWS = 14;
  var MAX_LOG_LINES = 18;            // two columns of nine
  var MAX_QUANTITY = 1000000;

  // Checksums printed by the native ome_bench for the same streams.
  var NATIVE_CHECKSUMS = {
    2000000: 'd0dcbb1111e1afb8',
    500000: 'dcc79e8f6de55ad5'
  };

  var REJECT_TEXT = ['', 'the quantity is zero', 'the price is outside the allowed band',
                     'that order ID is already in use', 'that order is no longer in the book'];
  var REJECT_CODE = ['NONE', 'ZERO_QUANTITY', 'INVALID_PRICE', 'DUPLICATE_ID', 'UNKNOWN_ORDER'];

  var TYPE_HELP = {};
  TYPE_HELP[LIMIT] = 'Trades at your price or better. Whatever is left waits in the book.';
  TYPE_HELP[MARKET] = 'Trades at once at the best prices on offer. Whatever is left is cancelled.';
  TYPE_HELP[IOC] = 'Trades at once at your price or better. Whatever is left is cancelled.';

  function byId(id) { return document.getElementById(id); }
  function rupees(ticks) { return (ticks / 100).toFixed(2); }
  function sideWord(side) { return side === BUY ? 'BUY' : 'SELL'; }
  function isMine(id) { return id > 0 && id < FIRST_SIMULATED_ID; }
  function grouped(n) { return n.toLocaleString('en-US'); }

  var engine = null;      // the WebAssembly module
  var myOrders = [];      // {id, side, price} of the user's resting orders
  var lastTradePrice = 0;
  var session = { trades: 0, shares: 0, events: 0 };  // totals since the market opened
  var pace = 8;           // simulated commands per second
  var owed = 0;           // fractional steps carried between ticks
  var busy = false;       // benchmark running
  var askRows = [], bidRows = [];

  // ---- Reading from the engine ----------------------------------------------

  function readEvents() {
    var events = [];
    var count = engine._ome_event_count();
    for (var i = 0; i < count; i++) {
      events.push({
        type: engine._ome_event_type(i),
        reason: engine._ome_event_reason(i),
        side: engine._ome_event_side(i),
        id: engine._ome_event_order_id(i),
        resting: engine._ome_event_resting_id(i),
        price: engine._ome_event_price(i),
        quantity: engine._ome_event_quantity(i)
      });
    }
    return events;
  }

  function readSide(side) {
    var levels = [];
    var count = engine._ome_depth_levels(side);
    for (var i = 0; i < count; i++) {
      levels.push({
        price: engine._ome_depth_price(side, i),
        quantity: engine._ome_depth_quantity(side, i),
        orders: engine._ome_depth_orders(side, i)
      });
    }
    return levels;
  }

  // ---- The event log and the trade tape -----------------------------------------

  function eventLine(e) {
    switch (e.type) {
      case ACCEPTED:
        return 'ACCEPTED id=' + e.id + ' side=' + sideWord(e.side) +
               ' price=' + (e.price ? rupees(e.price) : 'MARKET') + ' qty=' + e.quantity;
      case REJECTED:
        return 'REJECTED id=' + e.id + ' reason=' + REJECT_CODE[e.reason];
      case TRADE:
        return 'TRADE incoming=' + e.id + ' resting=' + e.resting +
               ' price=' + rupees(e.price) + ' qty=' + e.quantity;
      case CANCELLED:
        return 'CANCELLED id=' + e.id + ' qty=' + e.quantity;
      case MODIFIED:
        return 'MODIFIED id=' + e.id + ' price=' + rupees(e.price) + ' qty=' + e.quantity;
      default:
        return 'UNKNOWN EVENT';
    }
  }

  function clock() {
    var now = new Date();
    function two(n) { return (n < 10 ? '0' : '') + n; }
    return two(now.getHours()) + ':' + two(now.getMinutes()) + ':' + two(now.getSeconds());
  }

  function trimTo(parent, limit) {
    while (parent.children.length > limit) {
      parent.removeChild(parent.lastElementChild);
    }
  }

  // Appends events to the log and the tape; returns the prices that traded.
  function record(events) {
    var log = byId('event-log');
    var tape = byId('tape-rows');
    var tradedPrices = {};

    events.forEach(function (e) {
      var mine = isMine(e.id) || (e.type === TRADE && isMine(e.resting));

      var words = eventLine(e);
      var gap = words.indexOf(' ');
      var line = document.createElement('li');
      var kind = document.createElement('b');
      kind.textContent = words.slice(0, gap);
      line.appendChild(kind);
      line.appendChild(document.createTextNode(words.slice(gap)));
      if (mine) { line.className = 'mine'; }
      else if (e.type === REJECTED) { line.className = 'rejected'; }
      log.insertBefore(line, log.firstChild);

      if (e.type !== TRADE) { return; }

      var row = document.createElement('tr');
      if (mine) { row.className = 'mine'; }
      var time = document.createElement('td');
      time.textContent = clock();
      var price = document.createElement('td');
      // Coloured by the aggressor side.
      price.className = 'num ' + (e.side === BUY ? 'buy-text' : 'sell-text');
      price.textContent = rupees(e.price);
      var quantity = document.createElement('td');
      quantity.className = 'num';
      quantity.textContent = grouped(e.quantity);
      row.appendChild(time);
      row.appendChild(price);
      row.appendChild(quantity);
      tape.insertBefore(row, tape.firstChild);

      var move = byId('last-move');
      if (lastTradePrice && e.price > lastTradePrice) {
        move.className = 'up';
        move.textContent = '▲';
      } else if (lastTradePrice && e.price < lastTradePrice) {
        move.className = 'down';
        move.textContent = '▼';
      }
      byId('last-price').textContent = rupees(e.price);
      lastTradePrice = e.price;
      tradedPrices[e.price] = true;

      session.trades += 1;
      session.shares += e.quantity;
    });

    session.events += events.length;
    byId('stat-trades').textContent = grouped(session.trades);
    byId('stat-shares').textContent = grouped(session.shares);
    byId('stat-events').textContent = grouped(session.events);

    trimTo(log, MAX_LOG_LINES);
    trimTo(tape, MAX_TAPE_ROWS);
    byId('tape-empty').hidden = tape.children.length > 0;
    return tradedPrices;
  }

  // ---- Drawing the book ------------------------------------------------------------

  function cell(className) {
    var td = document.createElement('td');
    td.className = className;
    return td;
  }

  // Rows are created once and refilled on every update.
  function makeRow(side) {
    var tr = document.createElement('tr');
    tr.className = side === BUY ? 'bid-row' : 'ask-row';
    var row = {
      tr: tr, side: side, price: 0,
      bidCount: cell('num count'), bidQty: cell('qty bid-qty'),
      priceCell: cell('price'),
      askQty: cell('qty ask-qty'), askCount: cell('count'),
      button: document.createElement('button')
    };
    row.button.type = 'button';
    row.button.addEventListener('click', function () {
      if (row.price && !byId('order-price').disabled) {
        byId('order-price').value = rupees(row.price);
      }
    });
    row.priceCell.appendChild(row.button);
    [row.bidCount, row.bidQty, row.priceCell, row.askQty, row.askCount].forEach(function (td) {
      tr.appendChild(td);
    });
    return row;
  }

  function buildLadder() {
    var asks = byId('ask-rows'), bids = byId('bid-rows');
    for (var i = 0; i < LEVELS; i++) {
      var ask = makeRow(SELL), bid = makeRow(BUY);
      askRows.push(ask);
      bidRows.push(bid);
      // Asks: best price at the bottom, next to the spread. Bids: best at the top.
      asks.insertBefore(ask.tr, asks.firstChild);
      bids.appendChild(bid.tr);
    }
  }

  function fillRow(row, level, largest, tradedPrices, minePrices) {
    var qtyCell = row.side === BUY ? row.bidQty : row.askQty;
    var countCell = row.side === BUY ? row.bidCount : row.askCount;
    if (!level) {
      row.price = 0;
      row.button.textContent = '';
      row.button.disabled = true;
      row.button.removeAttribute('aria-label');
      qtyCell.textContent = '';
      countCell.textContent = '';
      qtyCell.style.setProperty('--fill', '0%');
      row.tr.classList.remove('mine', 'traded');
      return;
    }
    row.price = level.price;
    row.button.disabled = false;
    row.button.textContent = rupees(level.price);
    row.button.setAttribute('aria-label', 'Use price ' + rupees(level.price));
    qtyCell.textContent = grouped(level.quantity);
    countCell.textContent = level.orders;
    qtyCell.style.setProperty('--fill', Math.max(3, Math.round(100 * level.quantity / largest)) + '%');
    row.tr.classList.toggle('mine', !!minePrices[row.side + ':' + level.price]);

    if (tradedPrices && tradedPrices[level.price]) {
      row.tr.classList.remove('traded');
      void row.tr.offsetWidth;  // force reflow to restart the animation
      row.tr.classList.add('traded');
    }
  }

  function drawBook(tradedPrices) {
    engine._ome_depth_refresh(LEVELS);
    var bids = readSide(BUY), asks = readSide(SELL);

    var largest = 1;
    bids.concat(asks).forEach(function (level) { largest = Math.max(largest, level.quantity); });

    var minePrices = {};
    myOrders.forEach(function (order) { minePrices[order.side + ':' + order.price] = true; });

    for (var i = 0; i < LEVELS; i++) {
      fillRow(bidRows[i], bids[i], largest, tradedPrices, minePrices);
      fillRow(askRows[i], asks[i], largest, tradedPrices, minePrices);
    }

    var bestBid = engine._ome_best_bid(), bestAsk = engine._ome_best_ask();
    byId('spread').textContent = (bestBid && bestAsk) ? rupees(bestAsk - bestBid) : '–';
    byId('order-count').textContent = grouped(engine._ome_order_count());
  }

  // ---- Open orders ---------------------------------------------------------------------

  function drawMyOrders() {
    var list = byId('my-orders');
    list.textContent = '';

    // Drop orders that are no longer in the book.
    myOrders = myOrders.filter(function (order) {
      order.open = engine._ome_open_quantity(order.id);
      return order.open > 0;
    });

    myOrders.forEach(function (order) {
      var item = document.createElement('li');
      var text = document.createElement('span');
      var side = document.createElement('span');
      side.className = order.side === BUY ? 'buy-text' : 'sell-text';
      side.textContent = order.side === BUY ? 'Buy' : 'Sell';
      text.appendChild(side);
      text.appendChild(document.createTextNode(' ' + grouped(order.open) + ' at ₹' + rupees(order.price)));

      var cancel = document.createElement('button');
      cancel.type = 'button';
      cancel.className = 'quiet';
      cancel.textContent = 'Cancel';
      cancel.setAttribute('aria-label', 'Cancel order ' + order.id);
      cancel.addEventListener('click', function () { cancelOrder(order); });

      item.appendChild(text);
      item.appendChild(cancel);
      list.appendChild(item);
    });
    byId('my-orders-empty').hidden = myOrders.length > 0;
  }

  function showResult(text, rejected) {
    var result = byId('order-result');
    result.textContent = text;
    result.className = 'order-result' + (rejected ? ' rejected' : '');
  }

  function refresh(events) {
    var tradedPrices = record(events);
    drawMyOrders();
    drawBook(tradedPrices);
  }

  // ---- Placing and cancelling ------------------------------------------------------------

  function selectedSide() {
    return Number(document.querySelector('input[name="side"]:checked').value);
  }

  // One-sentence summary of what happened to an order.
  function describe(id, side, type, events) {
    var filled = 0, cost = 0, cancelled = 0, rejected = null;
    events.forEach(function (e) {
      if (e.type === REJECTED) { rejected = e; }
      if (e.type === TRADE && e.id === id) { filled += e.quantity; cost += e.quantity * e.price; }
      if (e.type === CANCELLED && e.id === id) { cancelled = e.quantity; }
    });
    if (rejected) {
      return { text: 'Order ' + id + ' was rejected: ' + REJECT_TEXT[rejected.reason] + '.', rejected: true };
    }

    var did = side === BUY ? 'bought' : 'sold';
    var other = side === BUY ? 'seller' : 'buyer';
    var waiting = engine._ome_open_quantity(id);
    var parts = [];
    if (filled > 0) {
      parts.push(did + ' ' + grouped(filled) + ' at ₹' + (cost / filled / 100).toFixed(2) +
                 (events.filter(function (e) { return e.type === TRADE; }).length > 1 ? ' on average' : ''));
    } else {
      parts.push('nothing traded');
    }
    if (waiting > 0) {
      parts.push(grouped(waiting) + ' waiting in the book');
    }
    if (cancelled > 0) {
      parts.push(grouped(cancelled) + ' cancelled because no ' + other + ' was left' +
                 (type === MARKET ? '' : ' at that price'));
    }
    var text = 'Order ' + id + ': ' + parts.join('; ') + '.';
    return { text: text, rejected: false };
  }

  function placeOrder(event) {
    event.preventDefault();
    if (busy) { return; }

    var side = selectedSide();
    var type = Number(byId('order-type').value);
    var quantity = Number(byId('order-quantity').value);
    var price = type === MARKET ? 0 : Math.round(Number(byId('order-price').value) * 100);

    // Only the input format is checked here; the engine validates price and quantity.
    if (byId('order-quantity').value.trim() === '' || !isFinite(quantity) || Math.floor(quantity) !== quantity) {
      showResult('Enter the quantity as a whole number.', true);
      return;
    }
    if (quantity > MAX_QUANTITY) {
      showResult('This page accepts at most ' + grouped(MAX_QUANTITY) + ' in one order.', true);
      return;
    }
    if (type !== MARKET && (byId('order-price').value.trim() === '' || !isFinite(price))) {
      showResult('Enter a price in rupees, for example 100.05.', true);
      return;
    }

    var id = engine._ome_submit(side, type, price, quantity);
    var events = readEvents();
    var outcome = describe(id, side, type, events);
    if (engine._ome_open_quantity(id) > 0) {
      myOrders.push({ id: id, side: side, price: price });
    }
    showResult(outcome.text, outcome.rejected);
    refresh(events);
  }

  function cancelOrder(order) {
    if (busy) { return; }
    var accepted = engine._ome_cancel(order.id);
    var events = readEvents();
    showResult(accepted ? 'Order ' + order.id + ' cancelled.'
                        : 'Order ' + order.id + ' could not be cancelled: it has already traded.', !accepted);
    refresh(events);
  }

  // Reports fills of the user's resting orders by simulated traders.
  function reportFills(events) {
    events.forEach(function (e) {
      if (e.type !== TRADE || !isMine(e.resting)) { return; }
      var order = myOrders.filter(function (o) { return o.id === e.resting; })[0];
      if (!order) { return; }
      showResult('Order ' + order.id + ': ' + (order.side === BUY ? 'bought ' : 'sold ') +
                 grouped(e.quantity) + ' at ₹' + rupees(e.price) + ' when a simulated ' +
                 (order.side === BUY ? 'seller' : 'buyer') + ' took your price.', false);
    });
  }

  // ---- The simulated market ------------------------------------------------------------------

  function tick() {
    if (busy || pace === 0 || document.hidden) { return; }
    owed += pace * TICK_MS / 1000;
    var steps = Math.floor(owed);
    if (steps === 0) { return; }
    owed -= steps;

    engine._ome_simulate(steps);
    var events = readEvents();
    reportFills(events);
    refresh(events);
  }

  function newMarket() {
    if (busy) { return; }
    engine._ome_reset(1 + Math.floor(Math.random() * 1000000));
    engine._ome_simulate(WARM_UP_STEPS);  // warm-up

    myOrders = [];
    lastTradePrice = 0;
    session = { trades: 0, shares: 0, events: 0 };
    byId('last-move').textContent = '';
    byId('last-move').className = '';
    byId('event-log').textContent = '';
    byId('tape-rows').textContent = '';
    byId('last-price').textContent = '–';
    showResult('', false);
    refresh([]);

    var bestBid = engine._ome_best_bid();
    byId('order-price').value = rupees(bestBid || 10000);
  }

  // ---- Controls ---------------------------------------------------------------------------------

  function syncTicket() {
    var side = selectedSide();
    var type = Number(byId('order-type').value);
    var button = byId('place-button');
    button.textContent = side === BUY ? 'Place buy order' : 'Place sell order';
    button.className = 'place ' + (side === BUY ? 'buy' : 'sell');
    byId('order-price').disabled = (type === MARKET);
    byId('type-help').textContent = TYPE_HELP[type];
  }

  // ---- Speed test ----------------------------------------------------------------------------------

  function hex8(value) {
    var text = (value >>> 0).toString(16);  // as unsigned
    return '00000000'.slice(text.length) + text;
  }

  // Lets the browser repaint before a long synchronous call.
  function afterPaint(next) {
    requestAnimationFrame(function () { setTimeout(next, 30); });
  }

  function runBenchmark() {
    if (busy) { return; }
    busy = true;
    var commands = Number(byId('bench-size').value);
    var button = byId('bench-button');
    var result = byId('bench-result');
    button.disabled = true;
    result.textContent = 'Preparing ' + grouped(commands) + ' commands…';

    afterPaint(function () {
      var prepared = engine._ome_bench_prepare(commands);
      result.textContent = 'Running…';

      afterPaint(function () {
        var started = performance.now();
        var trades = engine._ome_bench_run();
        var seconds = (performance.now() - started) / 1000;
        var checksum = hex8(engine._ome_bench_checksum_high()) + hex8(engine._ome_bench_checksum_low());
        engine._ome_bench_release();

        var perSecond = prepared / Math.max(seconds, 0.001);
        var expected = NATIVE_CHECKSUMS[commands];
        var verdict = document.createElement('span');
        if (checksum === expected) {
          verdict.className = 'ok';
          verdict.textContent = 'matches the native build exactly.';
        } else {
          verdict.className = 'bad';
          verdict.textContent = 'does not match the native build (' + expected + ').';
        }

        result.textContent = '';
        var headline = document.createElement('strong');
        headline.textContent = (perSecond / 1e6).toFixed(1) + ' million commands a second';
        var code = document.createElement('code');
        code.textContent = checksum;
        result.appendChild(headline);
        result.appendChild(document.createElement('br'));
        result.appendChild(document.createTextNode(
          grouped(prepared) + ' commands and ' + grouped(trades) + ' trades in ' +
          Math.round(seconds * 1000) + ' ms, on one thread. Checksum of every event: '));
        result.appendChild(code);
        result.appendChild(document.createTextNode(' '));
        result.appendChild(verdict);

        button.disabled = false;
        busy = false;
      });
    });
  }

  // ---- Start-up ---------------------------------------------------------------------------------------

  function start(module) {
    engine = module;
    buildLadder();

    byId('order-form').addEventListener('submit', placeOrder);
    byId('order-type').addEventListener('change', syncTicket);
    Array.prototype.forEach.call(document.querySelectorAll('input[name="side"]'), function (input) {
      input.addEventListener('change', syncTicket);
    });
    Array.prototype.forEach.call(document.querySelectorAll('input[name="pace"]'), function (input) {
      input.addEventListener('change', function () { pace = Number(input.value); owed = 0; });
    });
    byId('reset-button').addEventListener('click', newMarket);
    byId('bench-button').addEventListener('click', runBenchmark);

    // Default to the smaller run on phones.
    if (window.matchMedia('(max-width: 760px)').matches) {
      byId('bench-size').value = '500000';
    }

    syncTicket();
    newMarket();

    byId('load-status').hidden = true;
    byId('app').hidden = false;
    byId('speed').hidden = false;
    setInterval(tick, TICK_MS);
  }

  function failed(error) {
    var status = byId('load-status');
    status.className = 'load-status failed';
    status.textContent = 'The engine could not be loaded, so there is nothing to show. ' +
                         'Reload the page to try again.';
    if (window.console) { console.error(error); }
  }

  if (typeof createOme !== 'function') {
    failed(new Error('ome.js did not load'));
  } else {
    createOme().then(start).catch(failed);
  }
})();
