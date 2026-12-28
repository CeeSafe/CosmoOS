# A database made, closed, looked at whole and read again.
sqlite3=$STAGE$PREFIX/bin/sqlite3
cat > test.sql <<'END'
PRAGMA journal_mode = WAL;
CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT, half REAL);
WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 5000)
    INSERT INTO t SELECT i, printf('row %05d', i), i / 2.0 FROM n;
CREATE INDEX by_name ON t(name);
CREATE VIRTUAL TABLE words USING fts5(line);
INSERT INTO words SELECT name FROM t WHERE id % 100 = 0;
END
"$sqlite3" test.db < test.sql
[ "$("$sqlite3" test.db 'PRAGMA integrity_check')" = ok ]
[ "$("$sqlite3" test.db 'SELECT count(*), sum(half) FROM t')" = '5000|6251250.0' ]
[ "$("$sqlite3" test.db "SELECT count(*) FROM words WHERE words MATCH '04900'")" = 1 ]
[ "$("$sqlite3" test.db 'SELECT round(sqrt(2), 6)')" = 1.414214 ]
echo "sqlite3 $("$sqlite3" --version | cut -d ' ' -f 1): its database holds"
