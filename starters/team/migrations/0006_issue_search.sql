CREATE VIRTUAL TABLE issue_search USING fts5(title, content='issues', content_rowid='rowid');
INSERT INTO issue_search(issue_search) VALUES('rebuild');

CREATE TRIGGER issue_search_insert AFTER INSERT ON issues BEGIN
    INSERT INTO issue_search(rowid, title) VALUES(new.rowid, new.title);
END;

CREATE TRIGGER issue_search_update AFTER UPDATE OF title ON issues WHEN old.title != new.title BEGIN
    INSERT INTO issue_search(issue_search, rowid, title) VALUES('delete', old.rowid, old.title);
    INSERT INTO issue_search(rowid, title) VALUES(new.rowid, new.title);
END;

CREATE TRIGGER issue_search_delete AFTER DELETE ON issues BEGIN
    INSERT INTO issue_search(issue_search, rowid, title) VALUES('delete', old.rowid, old.title);
END;
